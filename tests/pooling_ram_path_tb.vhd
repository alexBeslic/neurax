library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.accel_types.all;

entity pooling_ram_path_tb is
end entity;

architecture sim of pooling_ram_path_tb is
    constant CLK_PERIOD : time := 10 ns;
    constant INPUT_HEIGHT : integer := 4;
    constant INPUT_WIDTH : integer := 4;
    constant OUTPUT_HEIGHT : integer := 2;
    constant OUTPUT_WIDTH : integer := 2;
    constant INPUT_WORDS : integer := INPUT_HEIGHT * INPUT_WIDTH;
    constant OUTPUT_BASE : integer := 13016;
    constant POOL_SIZE : integer := 2;
    constant STRIDE : integer := 2;
    type ram_t is array (0 to OUTPUT_BASE + OUTPUT_HEIGHT * OUTPUT_WIDTH - 1)
        of std_logic_vector(DATA_WIDTH-1 downto 0);
    type input_values_t is array (0 to INPUT_WORDS-1) of integer;
    constant INPUT_VALUES : input_values_t := (
        -8, 4, 12, -16,
        20, -23, 28, 32,
        -36, 40, 44, -48,
        52, -56, -60, 64
    );
    signal clk : std_logic := '0';
    signal rst : std_logic := '1';
    signal finished : boolean := false;
    signal start : std_logic := '0';
    signal done : std_logic;
    signal ready : std_logic;
    signal busy : std_logic;
    signal cfg : pooling_config_t := (
        pool_size => POOL_SIZE,
        stride => STRIDE,
        pool_type => MAX_POOL,
        channels => 1
    );
    signal batch_size : integer range 1 to MAX_BATCH_SIZE := 1;
    signal input_valid : std_logic := '0';
    signal input_data : data_array_1d(0 to 0) := (others => (others => '0'));
    signal input_addr : std_logic_vector(17 downto 0);
    signal input_read_en : std_logic;
    signal input_read_ready : std_logic;
    signal output_valid : std_logic;
    signal output_data : data_array_1d(0 to 0);
    signal output_addr : std_logic_vector(17 downto 0);
    signal output_write_en : std_logic;
    signal read_pending : std_logic := '0';
    signal read_pending_d : std_logic := '0';
    signal ram_address_reg : std_logic_vector(17 downto 0) := (others => '0');
    signal ram_q : std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');

    function init_ram return ram_t is
        variable contents : ram_t := (others => (others => '0'));
    begin
        for i in 0 to INPUT_WORDS-1 loop
            contents(i) := std_logic_vector(to_signed(INPUT_VALUES(i), DATA_WIDTH));
        end loop;
        return contents;
    end function;

    signal ram : ram_t := init_ram;

    function input_at(index : integer) return integer is
    begin
        return INPUT_VALUES(index);
    end function;

    function expected_pool(kind : pooling_type_t; output_index : integer)
        return integer is
        variable y : integer;
        variable x : integer;
        variable first : integer;
        variable a, b, c, d : integer;
        variable total : integer;
        variable max_value : integer;
        variable min_value : integer;
    begin
        y := output_index / OUTPUT_WIDTH;
        x := output_index mod OUTPUT_WIDTH;
        first := (y * STRIDE) * INPUT_WIDTH + x * STRIDE;
        a := input_at(first);
        b := input_at(first + 1);
        c := input_at(first + INPUT_WIDTH);
        d := input_at(first + INPUT_WIDTH + 1);
        total := a + b + c + d;
        max_value := a;
        min_value := a;
        if b > max_value then max_value := b; end if;
        if c > max_value then max_value := c; end if;
        if d > max_value then max_value := d; end if;
        if b < min_value then min_value := b; end if;
        if c < min_value then min_value := c; end if;
        if d < min_value then min_value := d; end if;
        case kind is
            when MAX_POOL => return max_value;
            when MIN_POOL => return min_value;
            when SUM_POOL => return total;
            when AVERAGE_POOL => return total / 4;
        end case;
    end function;
begin
    input_read_ready <= '0' when output_write_en = '1' else '1';

    clock_gen : process
    begin
        while not finished loop
            clk <= '0';
            wait for CLK_PERIOD / 2;
            clk <= '1';
            wait for CLK_PERIOD / 2;
        end loop;
        wait;
    end process;

    dut : entity work.pooling_block
        generic map (
            INPUT_HEIGHT => INPUT_HEIGHT,
            INPUT_WIDTH => INPUT_WIDTH,
            PARALLEL_CHANNELS => 1
        )
        port map (
            clk => clk,
            rst => rst,
            start => start,
            done => done,
            ready => ready,
            busy => busy,
            config => cfg,
            batch_size => batch_size,
            input_valid => input_valid,
            input_data => input_data,
            input_addr => input_addr,
            input_read_en => input_read_en,
            input_read_ready => input_read_ready,
            output_valid => output_valid,
            output_data => output_data,
            output_addr => output_addr,
            output_write_en => output_write_en
        );

    -- One outstanding read, registered address + registered output, and
    -- output-write priority match the accelerator's shared Port B behavior.
    ram_port : process(clk, rst)
        variable read_address : integer;
        variable write_address : integer;
    begin
        if rst = '1' then
            input_valid <= '0';
            input_data(0) <= (others => '0');
            read_pending <= '0';
            read_pending_d <= '0';
            ram_address_reg <= (others => '0');
            ram_q <= (others => '0');
        elsif rising_edge(clk) then
            read_address := to_integer(unsigned(ram_address_reg));
            ram_q <= ram(read_address);

            input_valid <= '0';
            read_pending_d <= read_pending;
            read_pending <= '0';
            if input_read_en = '1' and input_read_ready = '1' then
                read_pending <= '1';
            end if;
            if read_pending_d = '1' then
                input_valid <= '1';
                input_data(0) <= ram_q;
            end if;

            if output_write_en = '1' then
                assert to_integer(unsigned(output_addr)) < OUTPUT_HEIGHT * OUTPUT_WIDTH
                    report "pooling output address outside expected range"
                    severity failure;
                write_address := OUTPUT_BASE + to_integer(unsigned(output_addr));
                ram_address_reg <= std_logic_vector(to_unsigned(write_address, 18));
                ram(write_address) <= output_data(0);
            elsif input_read_en = '1' and input_read_ready = '1' then
                assert to_integer(unsigned(input_addr)) < INPUT_WORDS
                    report "pooling input address outside expected range"
                    severity failure;
                ram_address_reg <= input_addr;
            else
                ram_address_reg <= (others => '0');
            end if;
        end if;
    end process;

    stimulus : process
        type pool_types_t is array (0 to 3) of pooling_type_t;
        constant pool_types : pool_types_t := (MAX_POOL, AVERAGE_POOL, MIN_POOL, SUM_POOL);
        variable completed : boolean;
        variable result_value : integer;
    begin
        wait for 4 * CLK_PERIOD;
        wait until rising_edge(clk);
        rst <= '0';

        for mode in pool_types'range loop
            cfg.pool_type <= pool_types(mode);
            wait until rising_edge(clk) and ready = '1';
            start <= '1';
            wait until rising_edge(clk);
            start <= '0';

            completed := false;
            for cycle in 0 to 1000 loop
                wait until rising_edge(clk);
                if done = '1' then
                    completed := true;
                    exit;
                end if;
            end loop;
            assert completed
                report "Timeout waiting for pooling operation completion"
                severity failure;

            wait for 1 ns;
            for i in 0 to OUTPUT_HEIGHT * OUTPUT_WIDTH - 1 loop
                result_value := expected_pool(pool_types(mode), i);
                assert signed(ram(OUTPUT_BASE + i)) = to_signed(result_value, DATA_WIDTH)
                    report "pooling output mismatch at index " & integer'image(i)
                    severity failure;
            end loop;
        end loop;

        report "*** Pooling synchronous RAM-path test passed for MAX/AVERAGE/MIN/SUM ***"
            severity note;
        finished <= true;
        wait;
    end process;
end architecture;
