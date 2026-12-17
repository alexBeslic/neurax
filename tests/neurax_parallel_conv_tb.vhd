library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.accel_types.all;

entity neurax_parallel_conv_tb is
end entity;

architecture sim of neurax_parallel_conv_tb is
    constant FRAME_H : integer := 2;
    constant FRAME_W : integer := 2;
    constant OUTPUT_CHANNELS : integer := 5;
    constant OUTPUT_BASE : integer := 4 + 2 * OUTPUT_CHANNELS;

    type ram_t is array (0 to RAM_WORDS-1) of std_logic_vector(31 downto 0);
    function init_ram return ram_t is
        variable memory : ram_t := (others => (others => '0'));
    begin
        memory(0) := std_logic_vector(to_signed(256, 32));
        memory(1) := std_logic_vector(to_signed(512, 32));
        memory(2) := std_logic_vector(to_signed(768, 32));
        memory(3) := std_logic_vector(to_signed(1024, 32));
        return memory;
    end function;

    function mock_weight(group_index, lane : integer) return std_logic_vector is
    begin
        return std_logic_vector(to_signed(512 + (group_index * 4 + lane) * 256, 32));
    end function;

    function mock_bias(group_index, lane : integer) return std_logic_vector is
    begin
        return std_logic_vector(to_signed((group_index * 4 + lane) * 256, 32));
    end function;

    signal ram : ram_t := init_ram;
    signal clk : std_logic := '0';
    signal rst : std_logic := '1';
    signal start, done, ready : std_logic := '0';
    signal input_addr, output_addr, weight_addr : std_logic_vector(15 downto 0);
    signal bias_addr : std_logic_vector(7 downto 0);
    signal input_read_en, weight_read_en, bias_read_en : std_logic;
    signal input_data, weight_data, weight_data_lane1 : std_logic_vector(31 downto 0);
    signal weight_data_lane2, weight_data_lane3 : std_logic_vector(31 downto 0);
    signal bias_data, bias_data_lane1 : std_logic_vector(31 downto 0);
    signal bias_data_lane2, bias_data_lane3 : std_logic_vector(31 downto 0);
    signal output_data : std_logic_vector(31 downto 0);
    signal input_valid, weight_valid, bias_valid : std_logic;
    signal output_valid, output_write_en : std_logic;
    signal config : conv_config_t := (
        kernel_size => 1,
        stride => 1,
        padding => 0,
        input_channels => 1,
        output_channels => OUTPUT_CHANNELS
    );
begin
    clk <= not clk after 5 ns;

    dut : entity work.convolution_block
        generic map (
            INPUT_HEIGHT => FRAME_H,
            INPUT_WIDTH => FRAME_W
        )
        port map (
            clk => clk,
            rst => rst,
            start => start,
            done => done,
            ready => ready,
            config => config,
            batch_size => 1,
            frame_height => FRAME_H,
            frame_width => FRAME_W,
            input_valid => input_valid,
            input_data => input_data,
            input_addr => input_addr,
            input_read_en => input_read_en,
            weight_valid => weight_valid,
            weight_data => weight_data,
            weight_data_lane1 => weight_data_lane1,
            weight_data_lane2 => weight_data_lane2,
            weight_data_lane3 => weight_data_lane3,
            weight_addr => weight_addr,
            weight_read_en => weight_read_en,
            bias_valid => bias_valid,
            bias_data => bias_data,
            bias_data_lane1 => bias_data_lane1,
            bias_data_lane2 => bias_data_lane2,
            bias_data_lane3 => bias_data_lane3,
            bias_addr => bias_addr,
            bias_read_en => bias_read_en,
            output_valid => output_valid,
            output_data => output_data,
            output_addr => output_addr,
            output_write_en => output_write_en
        );

    -- The core receives four independently addressed weight/bias banks.
    input_data <= ram(to_integer(unsigned(input_addr)));
    input_valid <= input_read_en;
    weight_valid <= weight_read_en;
    weight_data <= mock_weight(to_integer(unsigned(weight_addr)), 0);
    weight_data_lane1 <= mock_weight(to_integer(unsigned(weight_addr)), 1);
    weight_data_lane2 <= mock_weight(to_integer(unsigned(weight_addr)), 2);
    weight_data_lane3 <= mock_weight(to_integer(unsigned(weight_addr)), 3);
    bias_data <= mock_bias(to_integer(unsigned(bias_addr)), 0);
    bias_data_lane1 <= mock_bias(to_integer(unsigned(bias_addr)), 1);
    bias_data_lane2 <= mock_bias(to_integer(unsigned(bias_addr)), 2);
    bias_data_lane3 <= mock_bias(to_integer(unsigned(bias_addr)), 3);
    bias_valid <= bias_read_en;

    ram_port_b : process(clk)
    begin
        if rising_edge(clk) then
            if output_write_en = '1' then
                ram(OUTPUT_BASE + to_integer(unsigned(output_addr))) <= output_data;
            end if;
        end if;
    end process;

    stimulus : process
        variable input_value, weight_value, bias_value, expected : integer;
        variable wait_cycles : natural := 0;
    begin
        wait for 40 ns;
        wait until rising_edge(clk);
        rst <= '0';
        wait until rising_edge(clk);
        start <= '1';
        wait until rising_edge(clk);
        start <= '0';

        while done = '0' and wait_cycles < 20000 loop
            wait until rising_edge(clk);
            wait_cycles := wait_cycles + 1;
        end loop;
        assert done = '1' report "parallel convolution timed out" severity failure;

        for pixel in 0 to 3 loop
            input_value := (pixel + 1) * 256;
            for channel in 0 to OUTPUT_CHANNELS-1 loop
                weight_value := 512 + channel * 256;
                bias_value := channel * 256;
                expected := (input_value * weight_value) / 256 + bias_value;
                assert ram(OUTPUT_BASE + pixel * OUTPUT_CHANNELS + channel) =
                    std_logic_vector(to_signed(expected, 32))
                    report "wrong output at pixel=" & integer'image(pixel) &
                           " channel=" & integer'image(channel) &
                           " expected=" & integer'image(expected) &
                           " actual=" & integer'image(to_integer(signed(
                               ram(OUTPUT_BASE + pixel * OUTPUT_CHANNELS + channel))))
                    severity failure;
            end loop;
        end loop;

        report "neurax_parallel_conv_tb: PASS; four lanes and partial output groups verified";
        wait;
    end process;
end architecture;

configuration neurax_parallel_conv_cfg of FPGA_accelerator is
    for behavioral
        for conv_inst : convolution_block
            use entity work.convolution_block(behavioral);
        end for;
    end for;
end configuration;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.accel_types.all;

entity neurax_parallel_accel_tb is
    generic (
        TEST_OUTPUT_CHANNELS : integer := 3
    );
end entity;

architecture sim of neurax_parallel_accel_tb is
    constant FRAME_H : integer := 2;
    constant FRAME_W : integer := 2;
    constant OUTPUT_CHANNELS : integer := TEST_OUTPUT_CHANNELS;
    constant OUTPUT_BASE : integer := 4 + 2 * OUTPUT_CHANNELS;

    type ram_t is array (0 to RAM_WORDS-1) of std_logic_vector(31 downto 0);
    function init_ram return ram_t is
        variable memory : ram_t := (others => (others => '0'));
    begin
        memory(0) := std_logic_vector(to_signed(256, 32));
        memory(1) := std_logic_vector(to_signed(512, 32));
        memory(2) := std_logic_vector(to_signed(768, 32));
        memory(3) := std_logic_vector(to_signed(1024, 32));
        for channel in 0 to OUTPUT_CHANNELS-1 loop
            memory(4 + channel) :=
                std_logic_vector(to_signed(512 + channel * 256, 32));
            memory(4 + OUTPUT_CHANNELS + channel) :=
                std_logic_vector(to_signed(channel * 256, 32));
        end loop;
        return memory;
    end function;

    signal ram : ram_t := init_ram;
    signal clk : std_logic := '0';
    signal rst : std_logic := '1';
    signal enable, start_operation : std_logic := '0';
    signal ram_rdaddress, ram_wraddress : std_logic_vector(15 downto 0);
    signal ram_q, ram_data : std_logic_vector(31 downto 0) := (others => '0');
    signal ram_wren : std_logic;
    signal operation_done, operation_busy, operation_error : std_logic;
    signal current_operation : std_logic_vector(1 downto 0);
    signal address_d1 : std_logic_vector(15 downto 0) := (others => '0');
begin
    clk <= not clk after 5 ns;

    dut : configuration work.neurax_parallel_conv_cfg
        generic map (
            INPUT_HEIGHT => FRAME_H,
            INPUT_WIDTH => FRAME_W,
            MAX_CHANNELS => 16
        )
        port map (
            clk => clk,
            rst => rst,
            enable => enable,
            operation_select => "00",
            start_operation => start_operation,
            configuration_valid => '1',
            conv_kernel_size => 1,
            conv_stride => 1,
            conv_padding => 0,
            conv_input_channels => 1,
            conv_output_channels => OUTPUT_CHANNELS,
            pool_size => 1,
            pool_stride => 1,
            pool_type => MAX_POOL,
            pool_channels => 1,
            activation_type => LINEAR,
            tensor_size => 1,
            alpha => (others => '0'),
            batch_size => 1,
            frame_height => FRAME_H,
            frame_width => FRAME_W,
            ram_rdaddress_o => ram_rdaddress,
            ram_q_i => ram_q,
            ram_wraddress_o => ram_wraddress,
            ram_data_o => ram_data,
            ram_wren_o => ram_wren,
            operation_done => operation_done,
            operation_busy => operation_busy,
            operation_error => operation_error,
            current_operation => current_operation
        );

    ram_port_b : process(clk)
    begin
        if rising_edge(clk) then
            address_d1 <= ram_rdaddress;
            ram_q <= ram(to_integer(unsigned(address_d1)));
            if ram_wren = '1' then
                ram(to_integer(unsigned(ram_wraddress))) <= ram_data;
            end if;
        end if;
    end process;

    stimulus : process
        variable input_value, weight_value, bias_value, expected : integer;
        variable wait_cycles : natural := 0;
    begin
        wait for 40 ns;
        wait until rising_edge(clk);
        rst <= '0';
        enable <= '1';
        start_operation <= '1';
        wait until rising_edge(clk);
        start_operation <= '0';

        while operation_done = '0' and wait_cycles < 20000 loop
            wait until rising_edge(clk);
            wait_cycles := wait_cycles + 1;
        end loop;
        assert operation_done = '1' report "accelerator convolution timed out" severity failure;
        assert operation_error = '0' report "accelerator rejected test configuration" severity failure;

        for pixel in 0 to 3 loop
            input_value := (pixel + 1) * 256;
            for channel in 0 to OUTPUT_CHANNELS-1 loop
                weight_value := 512 + channel * 256;
                bias_value := channel * 256;
                expected := (input_value * weight_value) / 256 + bias_value;
                assert ram(OUTPUT_BASE + pixel * OUTPUT_CHANNELS + channel) =
                    std_logic_vector(to_signed(expected, 32))
                    report "wrong loaded-bank output at pixel=" & integer'image(pixel) &
                           " channel=" & integer'image(channel)
                    severity failure;
            end loop;
        end loop;

        report "neurax_parallel_accel_tb: PASS; four-bank convolution verified";
        wait;
    end process;
end architecture;