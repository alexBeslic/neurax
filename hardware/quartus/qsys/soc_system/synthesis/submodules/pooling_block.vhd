-- Package za definiranje pooling operacija
library IEEE;
use IEEE.STD_LOGIC_1164.ALL;
use IEEE.NUMERIC_STD.ALL;
library IEEE;
use IEEE.STD_LOGIC_1164.ALL;
use IEEE.NUMERIC_STD.ALL;
use work.accel_types.all;
entity pooling_block is
    generic (
        INPUT_HEIGHT : integer := 32;
        INPUT_WIDTH : integer := 32;
        PARALLEL_CHANNELS : integer := 4  -- Broj kanala koji se procesiraju paralelno
    );
    port (
        clk : in std_logic;
        rst : in std_logic;
        
        -- Control signals
        start : in std_logic;
        done : out std_logic;
        ready : out std_logic;
        busy : out std_logic;
        
        -- Configuration
        config : in pooling_config_t;
        batch_size : in integer range 1 to MAX_BATCH_SIZE;
        frame_height : in integer range 1 to MAX_HEIGHT := INPUT_HEIGHT;
        frame_width  : in integer range 1 to MAX_WIDTH := INPUT_WIDTH;
        
        -- Input data interface
        input_valid : in std_logic;
        input_data : in data_array_1d(0 to PARALLEL_CHANNELS-1);
        input_addr : out std_logic_vector(19 downto 0);  -- Up to 128x128x16x4 tensor words
        input_read_en : out std_logic;
        input_read_ready : in std_logic := '1';
        
        -- Output data interface
        output_valid : out std_logic;
        output_data : out data_array_1d(0 to PARALLEL_CHANNELS-1);
        output_addr : out std_logic_vector(19 downto 0);
        output_write_en : out std_logic
    );
end pooling_block;

architecture behavioral of pooling_block is
    
    -- State machine
    type state_t is (
        IDLE, SETUP_DIMS, POOL_COMPUTE, AVERAGE_PREP,
        AVERAGE_DIVIDE, WRITE_OUTPUT, DONE_ST
    );
    signal current_state, next_state : state_t;
    
    -- Calculated dimensions
    signal output_height : integer range 0 to MAX_HEIGHT;
    signal output_width : integer range 0 to MAX_WIDTH;
    
    -- Counters
    signal batch_cnt : integer range 0 to MAX_BATCH_SIZE-1;
    signal channel_cnt : integer range 0 to MAX_CHANNELS-1;
    signal out_h_cnt : integer range 0 to MAX_HEIGHT-1;
    signal out_w_cnt : integer range 0 to MAX_WIDTH-1;
    signal pool_h_cnt : integer range 0 to MAX_POOL_SIZE-1;
    signal pool_w_cnt : integer range 0 to MAX_POOL_SIZE-1;
    signal read_inflight : std_logic;
    
    -- Pooling accumulatori za paralelne kanale
    type pool_accumulator_t is record
        value : signed(DATA_WIDTH+6-1 downto 0);
        count : integer range 0 to MAX_POOL_SIZE*MAX_POOL_SIZE;
        initialized : std_logic;
    end record;
    
    type pool_acc_array_t is array (0 to PARALLEL_CHANNELS-1) of pool_accumulator_t;
    signal pool_accumulators : pool_acc_array_t;

    -- Average pooling for non-power-of-two windows is performed iteratively.
    -- Keeping the divider state in registers avoids a long combinational path
    -- from the pooling accumulators to the shared RAM write port.
    subtype pool_word_t is signed(DATA_WIDTH+5 downto 0);
    subtype divide_word_t is unsigned(DATA_WIDTH+5 downto 0);
    type signed_pool_word_array_t is array (0 to PARALLEL_CHANNELS-1)
        of pool_word_t;
    type divide_word_array_t is array (0 to PARALLEL_CHANNELS-1)
        of divide_word_t;
    type divide_remainder_array_t is array (0 to PARALLEL_CHANNELS-1)
        of unsigned(6 downto 0);
    signal average_total : signed_pool_word_array_t;
    signal average_magnitude, average_quotient : divide_word_array_t;
    signal average_remainder : divide_remainder_array_t;
    signal average_negative : std_logic_vector(0 to PARALLEL_CHANNELS-1);
    signal average_divisor : unsigned(6 downto 0);
    signal average_bit_index : integer range 0 to DATA_WIDTH+5;

    signal pool_result_data : data_array_1d(0 to PARALLEL_CHANNELS-1);
    signal pool_result_addr : std_logic_vector(19 downto 0);
    signal current_output_addr : std_logic_vector(19 downto 0);
    signal final_window_pending : std_logic;
    
    -- Buffer za window podatke
    type window_buffer_t is array (0 to MAX_POOL_SIZE-1, 0 to MAX_POOL_SIZE-1) of data_array_1d(0 to PARALLEL_CHANNELS-1);
    signal window_buffer : window_buffer_t;
    signal window_valid : std_logic_vector(0 to MAX_POOL_SIZE*MAX_POOL_SIZE-1);
    
    -- Control signali
    signal pool_operation_active : std_logic;
    signal window_complete : std_logic;
    signal output_valid_driver : std_logic;
    
    -- Helper funkcije
    function calculate_output_dim(input_dim, pool_size, stride : integer) return integer is
    begin
        return (input_dim - pool_size) / stride + 1;
    end function;
    
    function max_of_two(a, b : signed) return signed is
    begin
        if a > b then
            return a;
        else
            return b;
        end if;
    end function;
    
    function min_of_two(a, b : signed) return signed is
    begin
        if a < b then
            return a;
        else
            return b;
        end if;
    end function;

    function divide_power_of_two_trunc(value : signed; shift_amount : natural)
        return signed is
        variable quotient : signed(value'range);
        variable has_remainder : boolean := false;
    begin
        -- Arithmetic shift rounds negative values down. Correct by one when
        -- discarded bits are nonzero to match signed division's truncation to 0.
        quotient := shift_right(value, shift_amount);
        if value(value'high) = '1' then
            for bit_index in 0 to shift_amount-1 loop
                if value(bit_index) = '1' then
                    has_remainder := true;
                end if;
            end loop;
            if has_remainder then
                quotient := quotient + 1;
            end if;
        end if;
        return quotient;
    end function;

    function saturate_data(value : signed) return std_logic_vector is
        constant MAX_DATA : signed(value'length-1 downto 0) := to_signed(2147483647, value'length);
        constant MIN_DATA : signed(value'length-1 downto 0) :=
            shift_left(to_signed(-1, value'length), DATA_WIDTH-1);
    begin
        if value > MAX_DATA then
            return x"7FFFFFFF";
        elsif value < MIN_DATA then
            return x"80000000";
        end if;
        return std_logic_vector(resize(value, DATA_WIDTH));
    end function;

begin
    
    -- Calculate output dimensions
    output_height <= calculate_output_dim(frame_height, config.pool_size, config.stride);
    output_width <= calculate_output_dim(frame_width, config.pool_size, config.stride);
    
    -- Main state machine
    process(clk, rst)
        variable input_value : signed(DATA_WIDTH-1 downto 0);
        variable total_value : pool_word_t;
        variable result_value : pool_word_t;
        variable remainder_next : unsigned(6 downto 0);
        variable quotient_next : divide_word_t;
    begin
        if rst = '1' then
            current_state <= IDLE;
            batch_cnt <= 0;
            channel_cnt <= 0;
            out_h_cnt <= 0;
            out_w_cnt <= 0;
            pool_h_cnt <= 0;
            pool_w_cnt <= 0;
            read_inflight <= '0';
            average_total <= (others => (others => '0'));
            average_magnitude <= (others => (others => '0'));
            average_quotient <= (others => (others => '0'));
            average_remainder <= (others => (others => '0'));
            average_negative <= (others => '0');
            average_divisor <= (others => '0');
            average_bit_index <= DATA_WIDTH+5;
            pool_result_data <= (others => (others => '0'));
            pool_result_addr <= (others => '0');
            final_window_pending <= '0';
            
            -- Reset pool accumulators
            for i in 0 to PARALLEL_CHANNELS-1 loop
                pool_accumulators(i).value <= (others => '0');
                pool_accumulators(i).count <= 0;
                pool_accumulators(i).initialized <= '0';
            end loop;
            
            -- Reset window buffer
            for h in 0 to MAX_POOL_SIZE-1 loop
                for w in 0 to MAX_POOL_SIZE-1 loop
                    for c in 0 to PARALLEL_CHANNELS-1 loop
                        window_buffer(h, w)(c) <= (others => '0');
                    end loop;
                end loop;
            end loop;
            
            window_valid <= (others => '0');
            
        elsif rising_edge(clk) then
            current_state <= next_state;
            
            case current_state is
                when IDLE =>
                    batch_cnt <= 0;
                    channel_cnt <= 0;
                    out_h_cnt <= 0;
                    out_w_cnt <= 0;
                    pool_h_cnt <= 0;
                    pool_w_cnt <= 0;
                    read_inflight <= '0';
                    
                    for i in 0 to PARALLEL_CHANNELS-1 loop
                        pool_accumulators(i).value <= (others => '0');
                        pool_accumulators(i).count <= 0;
                        pool_accumulators(i).initialized <= '0';
                    end loop;
                    
                when SETUP_DIMS =>
                    -- Pripremi za pooling operaciju
                    read_inflight <= '0';
                    for i in 0 to PARALLEL_CHANNELS-1 loop
                        pool_accumulators(i).value <= (others => '0');
                        pool_accumulators(i).count <= 0;
                        pool_accumulators(i).initialized <= '0';
                    end loop;
                    
                when POOL_COMPUTE =>
                    if input_valid = '1' then
                        read_inflight <= '0';
                    elsif read_inflight = '0' and input_read_ready = '1' then
                        read_inflight <= '1';
                    end if;

                    if input_valid = '1' and pool_operation_active = '1' then
                        -- Load data into window buffer
                        for c in 0 to PARALLEL_CHANNELS-1 loop
                            window_buffer(pool_h_cnt, pool_w_cnt)(c) <= input_data(c);
                        end loop;
                        
                        -- Process pooling za svaki kanal
                        for c in 0 to PARALLEL_CHANNELS-1 loop
                            case config.pool_type is
                                when MAX_POOL =>
                                    if pool_accumulators(c).initialized = '0' then
                                        pool_accumulators(c).value <= resize(signed(input_data(c)), DATA_WIDTH+6);
                                        pool_accumulators(c).initialized <= '1';
                                    else
                                        if resize(signed(input_data(c)), DATA_WIDTH+6) > pool_accumulators(c).value then
                                            pool_accumulators(c).value <= resize(signed(input_data(c)), DATA_WIDTH+6);
                                        end if;
                                    end if;
                                    
                                when MIN_POOL =>
                                    if pool_accumulators(c).initialized = '0' then
                                        pool_accumulators(c).value <= resize(signed(input_data(c)), DATA_WIDTH+6);
                                        pool_accumulators(c).initialized <= '1';
                                    else
                                        if resize(signed(input_data(c)), DATA_WIDTH+6) < pool_accumulators(c).value then
                                            pool_accumulators(c).value <= resize(signed(input_data(c)), DATA_WIDTH+6);
                                        end if;
                                    end if;
                                    
                                when AVERAGE_POOL | SUM_POOL =>
                                    pool_accumulators(c).value <= pool_accumulators(c).value + resize(signed(input_data(c)), DATA_WIDTH+6);
                                    
                                when others =>
                                    pool_accumulators(c).value <= resize(signed(input_data(c)), DATA_WIDTH+6);
                            end case;
                            
                            pool_accumulators(c).count <= pool_accumulators(c).count + 1;
                        end loop;
                        
                        -- Increment pool window counters
                        if pool_w_cnt < config.pool_size - 1 then
                            pool_w_cnt <= pool_w_cnt + 1;
                        elsif pool_h_cnt < config.pool_size - 1 then
                            pool_w_cnt <= 0;
                            pool_h_cnt <= pool_h_cnt + 1;
                        else
                            -- Window complete, move to next output position
                            pool_w_cnt <= 0;
                            pool_h_cnt <= 0;

                            -- Save the address before advancing the output
                            -- counters. The result is written in WRITE_OUTPUT.
                            pool_result_addr <= current_output_addr;
                            if batch_cnt = batch_size - 1 and
                               channel_cnt + PARALLEL_CHANNELS >= config.channels and
                               out_h_cnt = output_height - 1 and
                               out_w_cnt = output_width - 1 then
                                final_window_pending <= '1';
                            else
                                final_window_pending <= '0';
                            end if;

                            if config.pool_type = AVERAGE_POOL and
                               (config.pool_size = 3 or config.pool_size = 5 or
                                config.pool_size = 6 or config.pool_size = 7) then
                                average_divisor <= to_unsigned(
                                    config.pool_size * config.pool_size,
                                    average_divisor'length);
                                for c in 0 to PARALLEL_CHANNELS-1 loop
                                    average_total(c) <= pool_accumulators(c).value +
                                        resize(signed(input_data(c)), DATA_WIDTH+6);
                                end loop;
                            else
                                for c in 0 to PARALLEL_CHANNELS-1 loop
                                    input_value := signed(input_data(c));
                                    case config.pool_type is
                                        when MAX_POOL =>
                                            if pool_accumulators(c).initialized = '0' or
                                               resize(input_value, DATA_WIDTH+6) >
                                                   pool_accumulators(c).value then
                                                result_value := resize(input_value, DATA_WIDTH+6);
                                            else
                                                result_value := pool_accumulators(c).value;
                                            end if;
                                        when MIN_POOL =>
                                            if pool_accumulators(c).initialized = '0' or
                                               resize(input_value, DATA_WIDTH+6) <
                                                   pool_accumulators(c).value then
                                                result_value := resize(input_value, DATA_WIDTH+6);
                                            else
                                                result_value := pool_accumulators(c).value;
                                            end if;
                                        when SUM_POOL =>
                                            result_value := pool_accumulators(c).value +
                                                resize(input_value, DATA_WIDTH+6);
                                        when AVERAGE_POOL =>
                                            total_value := pool_accumulators(c).value +
                                                resize(input_value, DATA_WIDTH+6);
                                            case config.pool_size is
                                                when 1 => result_value := total_value;
                                                when 2 => result_value :=
                                                    divide_power_of_two_trunc(total_value, 2);
                                                when 4 => result_value :=
                                                    divide_power_of_two_trunc(total_value, 4);
                                                when 8 => result_value :=
                                                    divide_power_of_two_trunc(total_value, 6);
                                                when others => result_value := total_value;
                                            end case;
                                        when others =>
                                            result_value := resize(input_value, DATA_WIDTH+6);
                                    end case;
                                    pool_result_data(c) <= saturate_data(result_value);
                                end loop;
                            end if;
                            
                            -- Clear state for the next window.
                            for c in 0 to PARALLEL_CHANNELS-1 loop
                                pool_accumulators(c).value <= (others => '0');
                                pool_accumulators(c).count <= 0;
                                pool_accumulators(c).initialized <= '0';
                            end loop;
                            
                            -- Move to next output position
                            if out_w_cnt < output_width - 1 then
                                out_w_cnt <= out_w_cnt + 1;
                            elsif out_h_cnt < output_height - 1 then
                                out_w_cnt <= 0;
                                out_h_cnt <= out_h_cnt + 1;
                            elsif channel_cnt + PARALLEL_CHANNELS < config.channels then
                                out_w_cnt <= 0;
                                out_h_cnt <= 0;
                                channel_cnt <= channel_cnt + PARALLEL_CHANNELS;
                            elsif batch_cnt < batch_size - 1 then
                                out_w_cnt <= 0;
                                out_h_cnt <= 0;
                                channel_cnt <= 0;
                                batch_cnt <= batch_cnt + 1;
                            end if;
                        end if;
                    end if;

                when AVERAGE_PREP =>
                    -- Convert signed totals to unsigned magnitudes before
                    -- entering the one-bit-per-cycle restoring divider.
                    for c in 0 to PARALLEL_CHANNELS-1 loop
                        if average_total(c)(average_total(c)'high) = '1' then
                            average_negative(c) <= '1';
                            average_magnitude(c) <= unsigned(-average_total(c));
                        else
                            average_negative(c) <= '0';
                            average_magnitude(c) <= unsigned(average_total(c));
                        end if;
                        average_quotient(c) <= (others => '0');
                        average_remainder(c) <= (others => '0');
                    end loop;
                    average_bit_index <= DATA_WIDTH+5;

                when AVERAGE_DIVIDE =>
                    for c in 0 to PARALLEL_CHANNELS-1 loop
                        remainder_next := shift_left(average_remainder(c), 1);
                        remainder_next(0) := average_magnitude(c)(average_bit_index);
                        quotient_next := average_quotient(c);
                        if remainder_next >= average_divisor then
                            remainder_next := remainder_next - average_divisor;
                            quotient_next(average_bit_index) := '1';
                        else
                            quotient_next(average_bit_index) := '0';
                        end if;
                        average_remainder(c) <= remainder_next;
                        average_quotient(c) <= quotient_next;

                        if average_bit_index = 0 then
                            if average_negative(c) = '1' then
                                pool_result_data(c) <= saturate_data(-signed(quotient_next));
                            else
                                pool_result_data(c) <= saturate_data(signed(quotient_next));
                            end if;
                        end if;
                    end loop;
                    if average_bit_index > 0 then
                        average_bit_index <= average_bit_index - 1;
                    end if;
                    
                when WRITE_OUTPUT =>
                    -- The registered result and address are consumed by the
                    -- accelerator's shared RAM port while this state is active.
                    null;
                    
                when DONE_ST =>
                    null;
            end case;
        end if;
    end process;
    
    -- Next state logic
        process(current_state, start, batch_cnt, channel_cnt, out_h_cnt, out_w_cnt,
            pool_h_cnt, pool_w_cnt, batch_size, config, output_height, output_width,
            input_valid, window_complete, average_bit_index, final_window_pending)
    begin
        next_state <= current_state;
        
        case current_state is
            when IDLE =>
                if start = '1' then
                    next_state <= SETUP_DIMS;
                end if;
                
            when SETUP_DIMS =>
                next_state <= POOL_COMPUTE;
                
            when POOL_COMPUTE =>
                if input_valid = '1' and window_complete = '1' then
                    if config.pool_type = AVERAGE_POOL and
                       (config.pool_size = 3 or config.pool_size = 5 or
                        config.pool_size = 6 or config.pool_size = 7) then
                        next_state <= AVERAGE_PREP;
                    else
                        next_state <= WRITE_OUTPUT;
                    end if;
                end if;

            when AVERAGE_PREP =>
                next_state <= AVERAGE_DIVIDE;

            when AVERAGE_DIVIDE =>
                if average_bit_index = 0 then
                    next_state <= WRITE_OUTPUT;
                end if;
                
            when WRITE_OUTPUT =>
                if final_window_pending = '1' then
                    next_state <= DONE_ST;
                else
                    next_state <= POOL_COMPUTE;
                end if;
                
            when DONE_ST =>
                next_state <= IDLE;
                
            when others =>
                next_state <= IDLE;
        end case;
    end process;
    
    -- Input address generation
        input_address_gen: process(batch_cnt, out_h_cnt, out_w_cnt, pool_h_cnt, pool_w_cnt,
            channel_cnt, config, frame_height, frame_width)
        variable in_h, in_w : integer;
        variable base_addr : integer;
    begin
        in_h := out_h_cnt * config.stride + pool_h_cnt;
        in_w := out_w_cnt * config.stride + pool_w_cnt;
        
        -- 4D tensor indexing: [batch][height][width][channel]
        base_addr := ((batch_cnt * frame_height + in_h) * frame_width + in_w) *
                    config.channels + channel_cnt;
        
        input_addr <= std_logic_vector(to_unsigned(base_addr, 20));
    end process;
    
    -- Output address generation
    output_address_gen: process(batch_cnt, out_h_cnt, out_w_cnt, channel_cnt, config, output_height, output_width)
        variable out_addr : integer;
    begin
        out_addr := ((batch_cnt * output_height + out_h_cnt) * output_width + out_w_cnt) * 
                   config.channels + channel_cnt;
        
        current_output_addr <= std_logic_vector(to_unsigned(out_addr, 20));
    end process;

    output_addr <= pool_result_addr;
    output_data <= pool_result_data;
    
    -- Control signals
    pool_operation_active <= '1' when current_state = POOL_COMPUTE else '0';
    window_complete <= '1' when pool_h_cnt = config.pool_size - 1 and 
                              pool_w_cnt = config.pool_size - 1 else '0';
    
    input_read_en <= '1' when pool_operation_active = '1' and
                              read_inflight = '0' and
                              input_read_ready = '1' else '0';
    
    output_valid_driver <= '1' when current_state = WRITE_OUTPUT else '0';
    
    output_write_en <= output_valid_driver;
    output_valid <= output_valid_driver;

    -- Status signals
    ready <= '1' when current_state = IDLE else '0';
    busy <= '1' when current_state /= IDLE and current_state /= DONE_ST else '0';
    done <= '1' when current_state = DONE_ST else '0';
    
end behavioral;