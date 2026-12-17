library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.accel_types.all;

entity pooling_average_divider_tb is
    generic (
        POOL_SIZE : integer := 3
    );
end entity;

architecture sim of pooling_average_divider_tb is
    constant CLK_PERIOD : time := 10 ns;
    constant INPUT_HEIGHT : integer := POOL_SIZE;
    constant INPUT_WIDTH : integer := POOL_SIZE * 2;
    constant OUTPUT_HEIGHT : integer := 1;
    constant OUTPUT_WIDTH : integer := 2;
    constant INPUT_WORDS : integer := INPUT_HEIGHT * INPUT_WIDTH;
    constant OUTPUT_BASE : integer := 13016;
    type ram_t is array (0 to OUTPUT_BASE + OUTPUT_WIDTH - 1)
        of std_logic_vector(DATA_WIDTH-1 downto 0);
    type input_values_t is array (0 to INPUT_WORDS-1) of integer;
    function make_input_values return input_values_t is
        variable values : input_values_t := (others => 0);
        variable total : integer := 2 * POOL_SIZE * POOL_SIZE + 2;
    begin
        values(0) := total;
        values(POOL_SIZE) := -total;
        return values;
    end function;
    constant INPUT_VALUES : input_values_t := make_input_values;
    signal clk : std_logic := '0';
    signal rst : std_logic := '1';
    signal finished : boolean := false;
    signal start : std_logic := '0';
    signal done : std_logic;
    signal ready : std_logic;
    signal busy : std_logic;
    signal cfg : pooling_config_t := (
        pool_size => POOL_SIZE,
        stride => POOL_SIZE,
        pool_type => AVERAGE_POOL,
        channels => 1
    );
    signal batch_size : integer range 1 to MAX_BATCH_SIZE := 1;
    signal input_valid : std_logic := '0';
    signal input_data : data_array_1d(0 to 0) := (others => (others => '0'));
    signal input_addr : std_logic_vector(19 downto 0);
    signal input_read_en : std_logic;
    signal input_read_ready : std_logic;
    signal output_valid : std_logic;
    signal output_data : data_array_1d(0 to 0);
    signal output_addr : std_logic_vector(19 downto 0);
    signal output_write_en : std_logic;
    signal read_pending : std_logic := '0';
    signal read_pending_d : std_logic := '0';
    signal ram_address_reg : std_logic_vector(19 downto 0) := (others => '0');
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
                assert to_integer(unsigned(output_addr)) < OUTPUT_WIDTH
                    report "average-pooling output address outside expected range"
                    severity failure;
                write_address := OUTPUT_BASE + to_integer(unsigned(output_addr));
                ram_address_reg <= std_logic_vector(to_unsigned(write_address, 20));
                ram(write_address) <= output_data(0);
            elsif input_read_en = '1' and input_read_ready = '1' then
                assert to_integer(unsigned(input_addr)) < INPUT_WORDS
                    report "average-pooling input address outside expected range"
                    severity failure;
                ram_address_reg <= input_addr;
            else
                ram_address_reg <= (others => '0');
            end if;
        end if;
    end process;

    stimulus : process
        variable completed : boolean := false;
        variable expected_average : integer;
    begin
        wait for 4 * CLK_PERIOD;
        wait until rising_edge(clk);
        rst <= '0';

        wait until rising_edge(clk) and ready = '1';
        start <= '1';
        wait until rising_edge(clk);
        start <= '0';

        for cycle in 0 to 1000 loop
            wait until rising_edge(clk);
            if done = '1' then
                completed := true;
                exit;
            end if;
        end loop;
        assert completed
            report "Timeout waiting for iterative average pooling"
            severity failure;

        wait for 1 ns;
        expected_average := (2 * POOL_SIZE * POOL_SIZE + 2) /
            (POOL_SIZE * POOL_SIZE);
        assert signed(ram(OUTPUT_BASE)) = to_signed(expected_average, DATA_WIDTH)
            report "positive average did not truncate toward zero for pool size " &
                integer'image(POOL_SIZE)
            severity failure;
        assert signed(ram(OUTPUT_BASE + 1)) = to_signed(-expected_average, DATA_WIDTH)
            report "negative average did not truncate toward zero for pool size " &
                integer'image(POOL_SIZE)
            severity failure;
        report "*** Signed average-pooling test passed for pool size " &
            integer'image(POOL_SIZE) & " ***"
            severity note;
        finished <= true;
        wait;
    end process;
end architecture;
