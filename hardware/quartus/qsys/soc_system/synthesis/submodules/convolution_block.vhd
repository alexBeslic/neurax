-- Convolution Engine za FPGA
-- Implementacija 2D konvolucije sa padding, stride i bias

library IEEE;
use IEEE.STD_LOGIC_1164.ALL;
use IEEE.NUMERIC_STD.ALL;
use work.accel_types.all;

entity convolution_block is
    generic (
        INPUT_HEIGHT : integer := 8;
        INPUT_WIDTH : integer := 8
    );
    port (
        clk : in std_logic;
        rst : in std_logic;
        
        -- Control signals
        start : in std_logic;
        done : out std_logic;
        ready : out std_logic;
        
        -- Configuration
        config : in conv_config_t;
        batch_size : in integer range 1 to MAX_BATCH_SIZE;
        frame_height : in integer range 1 to MAX_HEIGHT := INPUT_HEIGHT;
        frame_width  : in integer range 1 to MAX_WIDTH := INPUT_WIDTH;
        
        -- Input data interface
        input_valid : in std_logic;
        input_data : in std_logic_vector(DATA_WIDTH-1 downto 0);
        input_addr : out std_logic_vector(15 downto 0);
        input_read_en : out std_logic;
        
        -- Weight data interface
        weight_valid : in std_logic;
        weight_data : in std_logic_vector(DATA_WIDTH-1 downto 0);
        weight_data_lane1 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
        weight_data_lane2 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
        weight_data_lane3 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
        weight_addr : out std_logic_vector(15 downto 0);
        weight_read_en : out std_logic;
        
        -- Bias data interface
        bias_valid : in std_logic;
        bias_data : in std_logic_vector(DATA_WIDTH-1 downto 0);
        bias_data_lane1 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
        bias_data_lane2 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
        bias_data_lane3 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
        bias_addr : out std_logic_vector(7 downto 0);
        bias_read_en : out std_logic;
        
        -- Output data interface
        output_valid : out std_logic;
        output_data : out std_logic_vector(DATA_WIDTH-1 downto 0);
        output_addr : out std_logic_vector(15 downto 0);
        output_write_en : out std_logic
    );
end convolution_block;

architecture behavioral of convolution_block is
    
    -- State machine
    type state_t is (IDLE, CONV_COMPUTE, WRITE_OUTPUT, DONE_ST);
    signal current_state, next_state : state_t;
    
    -- Counters
    signal batch_cnt : integer range 0 to MAX_BATCH_SIZE-1;
    signal out_ch_cnt : integer range 0 to MAX_CHANNELS-1;
    signal out_h_cnt : integer range 0 to MAX_HEIGHT-1;
    signal out_w_cnt : integer range 0 to MAX_WIDTH-1;
    signal in_ch_cnt : integer range 0 to MAX_CHANNELS-1;
    signal kh_cnt : integer range 0 to MAX_KERNEL_SIZE-1;
    signal kw_cnt : integer range 0 to MAX_KERNEL_SIZE-1;
    
    -- Calculated dimensions
    signal output_height : integer range 0 to MAX_HEIGHT;
    signal output_width : integer range 0 to MAX_WIDTH;
    
    -- Accumulator za konvoluciju
    -- 32x32-bit products are 64 bits. Up to 11x11x16=1936 products may be
    -- accumulated, so 74 signed bits preserve the full supported sum.
    signal conv_accumulator0, conv_accumulator1 : signed(73 downto 0);
    signal conv_accumulator2, conv_accumulator3 : signed(73 downto 0);
    signal mult_result0, mult_result1 : signed(63 downto 0);
    signal mult_result2, mult_result3 : signed(63 downto 0);
    
    -- Pipeline registri
    signal input_reg : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal bias_reg0, bias_reg1 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal bias_reg2, bias_reg3 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal output_lane : integer range 0 to 3;

    -- Track whether all output positions have been written
    signal last_output : std_logic;  -- '1' when current output is the very last one
    -- Track whether the kernel window for current output position is complete
    signal kernel_done : std_logic;
    signal input_in_bounds : std_logic;
    
    -- Helper funkcije
    function calculate_output_dim(input_dim, kernel_size, padding, stride : integer) return integer is
    begin
        return (input_dim + 2 * padding - kernel_size) / stride + 1;
    end function;
    
    function calculate_input_pos(out_pos, stride, k_pos, padding : integer) return integer is
    begin
        return out_pos * stride + k_pos - padding;
    end function;

    function saturate_q32(value : signed) return std_logic_vector is
    begin
        if value > to_signed(2147483647, value'length) then
            return x"7FFFFFFF";
        elsif value < to_signed(-2147483647 - 1, value'length) then
            return x"80000000";
        else
            return std_logic_vector(value(31 downto 0));
        end if;
    end function;

begin
    
    -- Calculate output dimensions
    output_height <= calculate_output_dim(frame_height, config.kernel_size, config.padding, config.stride);
    output_width <= calculate_output_dim(frame_width, config.kernel_size, config.padding, config.stride);

    input_in_bounds <= '1' when
        calculate_input_pos(out_h_cnt, config.stride, kh_cnt, config.padding) >= 0 and
        calculate_input_pos(out_h_cnt, config.stride, kh_cnt, config.padding) < frame_height and
        calculate_input_pos(out_w_cnt, config.stride, kw_cnt, config.padding) >= 0 and
        calculate_input_pos(out_w_cnt, config.stride, kw_cnt, config.padding) < frame_width
        else '0';

    -- Detect when kernel iteration for current output position is at its last element
    kernel_done <= '1' when kh_cnt = config.kernel_size - 1 and
                            kw_cnt = config.kernel_size - 1 and
                            in_ch_cnt = config.input_channels - 1
                       else '0';

    -- Detect when current output position is the very last one
    last_output <= '1' when batch_cnt = batch_size - 1 and
                            out_ch_cnt + 4 >= config.output_channels and
                            out_h_cnt = output_height - 1 and
                            out_w_cnt = output_width - 1
                       else '0';

    -- State machine process
    process(clk, rst)
    begin
        if rst = '1' then
            current_state <= IDLE;
            batch_cnt <= 0;
            out_ch_cnt <= 0;
            out_h_cnt <= 0;
            out_w_cnt <= 0;
            in_ch_cnt <= 0;
            kh_cnt <= 0;
            kw_cnt <= 0;
            conv_accumulator0 <= (others => '0');
            conv_accumulator1 <= (others => '0');
            conv_accumulator2 <= (others => '0');
            conv_accumulator3 <= (others => '0');
            mult_result0 <= (others => '0');
            mult_result1 <= (others => '0');
            mult_result2 <= (others => '0');
            mult_result3 <= (others => '0');
            output_lane <= 0;
        elsif rising_edge(clk) then
            current_state <= next_state;
            
            case current_state is
                when IDLE =>
                    batch_cnt <= 0;
                    out_ch_cnt <= 0;
                    out_h_cnt <= 0;
                    out_w_cnt <= 0;
                    in_ch_cnt <= 0;
                    kh_cnt <= 0;
                    kw_cnt <= 0;
                    conv_accumulator0 <= (others => '0');
                    conv_accumulator1 <= (others => '0');
                    conv_accumulator2 <= (others => '0');
                    conv_accumulator3 <= (others => '0');
                    mult_result0 <= (others => '0');
                    mult_result1 <= (others => '0');
                    mult_result2 <= (others => '0');
                    mult_result3 <= (others => '0');
                    output_lane <= 0;
                    
                when CONV_COMPUTE =>
                    -- Multiply-accumulate operacija
                    if input_valid = '1' and weight_valid = '1' then
                        -- Compute multiply (registered for timing)
                        if input_in_bounds = '1' then
                            mult_result0 <= signed(input_data) * signed(weight_data);
                            if out_ch_cnt + 1 < config.output_channels then
                                mult_result1 <= signed(input_data) * signed(weight_data_lane1);
                            else
                                mult_result1 <= (others => '0');
                            end if;
                            if out_ch_cnt + 2 < config.output_channels then
                                mult_result2 <= signed(input_data) * signed(weight_data_lane2);
                            else
                                mult_result2 <= (others => '0');
                            end if;
                            if out_ch_cnt + 3 < config.output_channels then
                                mult_result3 <= signed(input_data) * signed(weight_data_lane3);
                            else
                                mult_result3 <= (others => '0');
                            end if;
                        else
                            mult_result0 <= (others => '0');
                            mult_result1 <= (others => '0');
                            mult_result2 <= (others => '0');
                            mult_result3 <= (others => '0');
                        end if;
                        -- Accumulate: add previous mult result to accumulator
                        -- (1-cycle pipeline: we accumulate the result from the
                        --  previous cycle's multiply)
                        conv_accumulator0 <= conv_accumulator0 + resize(mult_result0, conv_accumulator0'length);
                        conv_accumulator1 <= conv_accumulator1 + resize(mult_result1, conv_accumulator1'length);
                        conv_accumulator2 <= conv_accumulator2 + resize(mult_result2, conv_accumulator2'length);
                        conv_accumulator3 <= conv_accumulator3 + resize(mult_result3, conv_accumulator3'length);
                        
                        -- Advance kernel counters (kw -> kh -> in_ch)
                        if kw_cnt < config.kernel_size - 1 then
                            kw_cnt <= kw_cnt + 1;
                        elsif kh_cnt < config.kernel_size - 1 then
                            kw_cnt <= 0;
                            kh_cnt <= kh_cnt + 1;
                        elsif in_ch_cnt < config.input_channels - 1 then
                            kw_cnt <= 0;
                            kh_cnt <= 0;
                            in_ch_cnt <= in_ch_cnt + 1;
                        else
                            -- Kernel window complete for this output position.
                            -- Counters stay at max - they'll be reset in WRITE_OUTPUT.
                            null;
                        end if;
                    end if;
                    
                when WRITE_OUTPUT =>
                    if output_lane < 3 and
                       out_ch_cnt + output_lane + 1 < config.output_channels then
                        output_lane <= output_lane + 1;
                    else
                        -- Serialize the valid lane writes, then advance one
                        -- four-channel output group.
                        output_lane <= 0;
                        kw_cnt <= 0;
                        kh_cnt <= 0;
                        in_ch_cnt <= 0;
                        conv_accumulator0 <= (others => '0');
                        conv_accumulator1 <= (others => '0');
                        conv_accumulator2 <= (others => '0');
                        conv_accumulator3 <= (others => '0');
                        mult_result0 <= (others => '0');
                        mult_result1 <= (others => '0');
                        mult_result2 <= (others => '0');
                        mult_result3 <= (others => '0');

                        if not (last_output = '1') then
                            if out_w_cnt < output_width - 1 then
                                out_w_cnt <= out_w_cnt + 1;
                            elsif out_h_cnt < output_height - 1 then
                                out_w_cnt <= 0;
                                out_h_cnt <= out_h_cnt + 1;
                            elsif out_ch_cnt + 4 < config.output_channels then
                                out_w_cnt <= 0;
                                out_h_cnt <= 0;
                                out_ch_cnt <= out_ch_cnt + 4;
                            elsif batch_cnt < batch_size - 1 then
                                out_w_cnt <= 0;
                                out_h_cnt <= 0;
                                out_ch_cnt <= 0;
                                batch_cnt <= batch_cnt + 1;
                            end if;
                        end if;
                    end if;

                when others =>
                    null;
            end case;
        end if;
    end process;
    
    -- Next state logic
        process(current_state, start, kernel_done, last_output, input_valid,
            weight_valid, output_lane, out_ch_cnt, config)
    begin
        next_state <= current_state;
        
        case current_state is
            when IDLE =>
                if start = '1' then
                    next_state <= CONV_COMPUTE;
                end if;
                
            when CONV_COMPUTE =>
                -- When kernel is done and we get the last valid data,
                -- transition to write the output
                if input_valid = '1' and weight_valid = '1' and kernel_done = '1' then
                    next_state <= WRITE_OUTPUT;
                end if;
                
            when WRITE_OUTPUT =>
                     if output_lane < 3 and
                         out_ch_cnt + output_lane + 1 < config.output_channels then
                    next_state <= WRITE_OUTPUT;
                elsif last_output = '1' then
                    -- All outputs written, we're done
                    next_state <= DONE_ST;
                else
                    -- More output positions to compute
                    next_state <= CONV_COMPUTE;
                end if;
                
            when DONE_ST =>
                next_state <= IDLE;
                
            when others =>
                next_state <= IDLE;
        end case;
    end process;
    
    -- Address generation
            process(current_state, batch_cnt, out_ch_cnt, out_h_cnt, out_w_cnt,
            in_ch_cnt, kh_cnt, kw_cnt, config, output_height, output_width,
                frame_height, frame_width, output_lane)
            variable in_h_pos, in_w_pos, output_channel_offset : integer;
    begin
        -- Input address calculation
        in_h_pos := calculate_input_pos(out_h_cnt, config.stride, kh_cnt, config.padding);
        in_w_pos := calculate_input_pos(out_w_cnt, config.stride, kw_cnt, config.padding);
        
        if in_h_pos >= 0 and in_h_pos < frame_height and
           in_w_pos >= 0 and in_w_pos < frame_width then
            input_addr <= std_logic_vector(to_unsigned(
            ((batch_cnt * frame_height + in_h_pos) * frame_width + in_w_pos) *
                config.input_channels + in_ch_cnt, 16));
        else
            input_addr <= (others => '0');
        end if;
        
        -- Weight address calculation
        weight_addr <= std_logic_vector(to_unsigned(
            ((kh_cnt * config.kernel_size + kw_cnt) * config.input_channels + in_ch_cnt) *
            ((config.output_channels + 3) / 4) + out_ch_cnt / 4, 16));
        
        -- Bias address
        bias_addr <= std_logic_vector(to_unsigned(out_ch_cnt / 4, 8));
        
        -- Output address
        output_channel_offset := 0;
        output_channel_offset := output_lane;
        output_addr <= std_logic_vector(to_unsigned(
            ((batch_cnt * output_height + out_h_cnt) * output_width + out_w_cnt) * 
            config.output_channels + out_ch_cnt + output_channel_offset, 16));
    end process;
    
    -- Control signals
    input_read_en <= '1' when current_state = CONV_COMPUTE else '0';
    weight_read_en <= '1' when current_state = CONV_COMPUTE else '0';
    bias_read_en <= '1' when current_state = CONV_COMPUTE and 
                             in_ch_cnt = 0 and kh_cnt = 0 and kw_cnt = 0 else '0';
    
    output_write_en <= '1' when current_state = WRITE_OUTPUT else '0';
    
    -- Output data: accumulator result (with final multiply added) + bias
    -- The accumulator contains the sum of all but the last multiply.
    -- We add the last mult_result and bias in the output.
    output_data <= saturate_q32(
        shift_right(conv_accumulator0 + resize(mult_result0, conv_accumulator0'length), FRAC_WIDTH) +
        resize(signed(bias_reg0), conv_accumulator0'length)
    ) when output_lane = 0 else saturate_q32(
        shift_right(conv_accumulator1 + resize(mult_result1, conv_accumulator1'length), FRAC_WIDTH) +
        resize(signed(bias_reg1), conv_accumulator1'length)
    ) when output_lane = 1 else saturate_q32(
        shift_right(conv_accumulator2 + resize(mult_result2, conv_accumulator2'length), FRAC_WIDTH) +
        resize(signed(bias_reg2), conv_accumulator2'length)
    ) when output_lane = 2 else saturate_q32(
        shift_right(conv_accumulator3 + resize(mult_result3, conv_accumulator3'length), FRAC_WIDTH) +
        resize(signed(bias_reg3), conv_accumulator3'length)
    );
    
    output_valid <= '1' when current_state = WRITE_OUTPUT else '0';
    ready <= '1' when current_state = IDLE else '0';
    done <= '1' when current_state = DONE_ST else '0';

    -- Pipeline registri for bias
    process(clk)
    begin
        if rising_edge(clk) then
            if bias_valid = '1' then
                bias_reg0 <= bias_data;
                bias_reg1 <= bias_data_lane1;
                bias_reg2 <= bias_data_lane2;
                bias_reg3 <= bias_data_lane3;
            end if;
        end if;
    end process;

end behavioral;