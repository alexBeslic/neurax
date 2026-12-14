-- Top-level FPGA Accelerator sa selektorom operacije
-- Rewritten to use a shared dual-port RAM interface (port B)
-- The accelerator drives read/write addresses and receives/sends data
-- through a single RAM port, with internal muxing per active operation.
library IEEE;
use IEEE.STD_LOGIC_1164.ALL;
use IEEE.NUMERIC_STD.ALL;

-- Globalni paket za tipove i konstante
package accel_types is
    -- Opšti parametri
    constant DATA_WIDTH    : integer := 32;
    constant FRAC_WIDTH    : integer := 8;
    constant INT_WIDTH     : integer := DATA_WIDTH - FRAC_WIDTH;
    constant RAM_WORDS     : integer := 65536;

    constant MAX_BATCH_SIZE : integer := 4;

    -- Maksimalne dimenzije
    constant MAX_HEIGHT      : integer := 128;
    constant MAX_WIDTH       : integer := 128;
    constant MAX_CHANNELS    : integer := 16;

    -- Konvolucija
    constant MAX_KERNEL_SIZE : integer := 11;

    type conv_config_t is record
        kernel_size      : integer range 1 to MAX_KERNEL_SIZE;
        stride           : integer range 1 to 4;
        padding          : integer range 0 to MAX_KERNEL_SIZE/2;
        input_channels   : integer range 1 to MAX_CHANNELS;
        output_channels  : integer range 1 to MAX_CHANNELS;
    end record;

    -- Pooling
    constant MAX_POOL_SIZE : integer := 8;

    type pooling_type_t is (MAX_POOL, AVERAGE_POOL, MIN_POOL, SUM_POOL);

    type pooling_config_t is record
        pool_size : integer range 1 to MAX_POOL_SIZE;
        stride    : integer range 1 to MAX_POOL_SIZE;
        pool_type : pooling_type_t;
        channels  : integer range 1 to MAX_CHANNELS;
    end record;

    -- Aktivacije
    constant MAX_TENSOR_SIZE   : integer := 65535;
    constant SIGMOID_LUT_SIZE  : integer := 256;
    constant TANH_LUT_SIZE     : integer := 256;
    constant EXP_LUT_SIZE      : integer := 128;

    type activation_type_t is (RELU, SIGMOID, TANH, LINEAR, LEAKY_RELU, ELU);

    -- Array tipovi (koristimo std_logic_vector radi kompatibilnosti sa portovima)
    type data_array_1d is array (natural range <>) of std_logic_vector(DATA_WIDTH-1 downto 0);
    type data_array_2d is array (natural range <>, natural range <>) of std_logic_vector(DATA_WIDTH-1 downto 0);
    type data_array_3d is array (natural range <>, natural range <>, natural range <>) of std_logic_vector(DATA_WIDTH-1 downto 0);

    type data_array_t is array (natural range <>) of std_logic_vector(DATA_WIDTH-1 downto 0);
    type lut_array_t  is array (0 to 255) of std_logic_vector(DATA_WIDTH-1 downto 0);

end package accel_types;

library IEEE;
use IEEE.STD_LOGIC_1164.ALL;
use IEEE.NUMERIC_STD.ALL;

use work.accel_types.all;

entity FPGA_accelerator is
    generic (
        INPUT_HEIGHT        : integer := 8;
        INPUT_WIDTH         : integer := 8;
        MAX_CHANNELS        : integer := 4;
        PARALLEL_UNITS      : integer := 1
    );
    port (
        clk : in std_logic;
        rst : in std_logic;

        -- Control signals
        enable : in std_logic;
        operation_select : in std_logic_vector(1 downto 0);
        start_operation : in std_logic;
        configuration_valid : in std_logic;

        -- Configuration inputs
        conv_kernel_size     : in integer range 1 to MAX_KERNEL_SIZE;
        conv_stride          : in integer range 1 to 4;
        conv_padding         : in integer range 0 to MAX_KERNEL_SIZE/2;
        conv_input_channels  : in integer range 1 to MAX_CHANNELS;
        conv_output_channels : in integer range 1 to MAX_CHANNELS;

        pool_size    : in integer range 1 to MAX_POOL_SIZE;
        pool_stride  : in integer range 1 to MAX_POOL_SIZE;
        pool_type    : in pooling_type_t;
        pool_channels: in integer range 1 to MAX_CHANNELS;

        activation_type : in activation_type_t;
        tensor_size     : in integer range 1 to MAX_TENSOR_SIZE;
        alpha           : in std_logic_vector(DATA_WIDTH-1 downto 0);

        batch_size : in integer range 1 to MAX_BATCH_SIZE;
        frame_height : in integer range 1 to MAX_HEIGHT := INPUT_HEIGHT;
        frame_width  : in integer range 1 to MAX_WIDTH := INPUT_WIDTH;

        -- Shared RAM Port B Interface (directly drives dual-port RAM)
        ram_rdaddress_o : out std_logic_vector(15 downto 0);
        ram_q_i         : in  std_logic_vector(31 downto 0);
        ram_wraddress_o : out std_logic_vector(15 downto 0);
        ram_data_o      : out std_logic_vector(31 downto 0);
        ram_wren_o      : out std_logic;

        -- Status signals
        operation_done    : out std_logic;
        operation_busy    : out std_logic;
        operation_error   : out std_logic;
        current_operation : out std_logic_vector(1 downto 0)
    );
end FPGA_accelerator;

architecture behavioral of FPGA_accelerator is

    -- Component declarations
    component convolution_block
        generic (
            INPUT_HEIGHT : integer := 8;
            INPUT_WIDTH  : integer := 8
        );
        port (
            clk            : in  std_logic;
            rst            : in  std_logic;
            start          : in  std_logic;
            done           : out std_logic;
            ready          : out std_logic;
            config         : in  conv_config_t;
            batch_size     : in  integer range 1 to MAX_BATCH_SIZE;
            frame_height   : in  integer range 1 to MAX_HEIGHT := INPUT_HEIGHT;
            frame_width    : in  integer range 1 to MAX_WIDTH := INPUT_WIDTH;
            input_valid    : in  std_logic;
            input_data     : in  std_logic_vector(DATA_WIDTH-1 downto 0);
            input_addr     : out std_logic_vector(15 downto 0);
            input_read_en  : out std_logic;
            weight_valid   : in  std_logic;
            weight_data    : in  std_logic_vector(DATA_WIDTH-1 downto 0);
            weight_data_lane1 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
            weight_data_lane2 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
            weight_data_lane3 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
            weight_addr    : out std_logic_vector(15 downto 0);
            weight_read_en : out std_logic;
            bias_valid     : in  std_logic;
            bias_data      : in  std_logic_vector(DATA_WIDTH-1 downto 0);
            bias_data_lane1 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
            bias_data_lane2 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
            bias_data_lane3 : in std_logic_vector(DATA_WIDTH-1 downto 0) := (others => '0');
            bias_addr      : out std_logic_vector(7 downto 0);
            bias_read_en   : out std_logic;
            output_valid   : out std_logic;
            output_data    : out std_logic_vector(DATA_WIDTH-1 downto 0);
            output_addr    : out std_logic_vector(15 downto 0);
            output_write_en: out std_logic
        );
    end component;

    component pooling_block
        generic (
            INPUT_HEIGHT      : integer := 32;
            INPUT_WIDTH       : integer := 32;
            PARALLEL_CHANNELS : integer := 1
        );
        port (
            clk              : in  std_logic;
            rst              : in  std_logic;
            start            : in  std_logic;
            done             : out std_logic;
            ready            : out std_logic;
            busy             : out std_logic;
            config           : in  pooling_config_t;
            batch_size       : in  integer range 1 to MAX_BATCH_SIZE;
            frame_height     : in  integer range 1 to MAX_HEIGHT := INPUT_HEIGHT;
            frame_width      : in  integer range 1 to MAX_WIDTH := INPUT_WIDTH;
            input_valid      : in  std_logic;
            input_data       : in  data_array_1d(0 to PARALLEL_CHANNELS-1);
            input_addr       : out std_logic_vector(19 downto 0);
            input_read_en    : out std_logic;
            input_read_ready : in  std_logic := '1';
            output_valid     : out std_logic;
            output_data      : out data_array_1d(0 to PARALLEL_CHANNELS-1);
            output_addr      : out std_logic_vector(19 downto 0);
            output_write_en  : out std_logic
        );
    end component;

    component activation_block
        generic (
            PIPELINE_STAGES : integer := 3;
            PARALLEL_UNITS  : integer := 1
        );
        port (
            clk              : in  std_logic;
            rst              : in  std_logic;
            start            : in  std_logic;
            done             : out std_logic;
            ready            : out std_logic;
            busy             : out std_logic;
            activation_type  : in  activation_type_t;
            tensor_size      : in  integer range 1 to MAX_TENSOR_SIZE;
            alpha            : in  std_logic_vector(DATA_WIDTH-1 downto 0);
            input_valid      : in  std_logic;
            input_data       : in  data_array_t(0 to PARALLEL_UNITS-1);
            input_addr       : out std_logic_vector(15 downto 0);
            input_read_en    : out std_logic;
            input_read_ready : in  std_logic := '1';
            output_valid     : out std_logic;
            output_data      : out data_array_t(0 to PARALLEL_UNITS-1);
            output_addr      : out std_logic_vector(15 downto 0);
            output_write_en  : out std_logic
        );
    end component;

    -- Internal config records
    signal conv_config    : conv_config_t;
    signal pooling_config : pooling_config_t;

    -- Control signals per block
    signal conv_start, conv_done, conv_ready : std_logic;
    signal pool_start, pool_done, pool_ready, pool_busy : std_logic;
    signal act_start,  act_done,  act_ready,  act_busy  : std_logic;

    -- Convolution block wires
    signal conv_input_valid   : std_logic;
    signal conv_input_data    : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_weight_valid  : std_logic;
    signal conv_weight_data   : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_weight_data_lane1 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_weight_data_lane2 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_weight_data_lane3 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_bias_valid    : std_logic;
    signal conv_bias_data     : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_bias_data_lane1 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_bias_data_lane2 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_bias_data_lane3 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_output_valid  : std_logic;
    signal conv_output_data   : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal conv_input_addr    : std_logic_vector(15 downto 0);
    signal conv_weight_addr   : std_logic_vector(15 downto 0);
    signal conv_output_addr   : std_logic_vector(15 downto 0);
    signal conv_bias_addr     : std_logic_vector(7 downto 0);
    signal conv_input_read_en : std_logic;
    signal conv_weight_read_en: std_logic;
    signal conv_bias_read_en  : std_logic;
    signal conv_output_write_en : std_logic;

    -- Pooling block wires
    signal pool_input_valid   : std_logic;
    signal pool_input_data    : data_array_1d(0 to PARALLEL_UNITS-1);
    signal pool_output_valid  : std_logic;
    signal pool_output_data   : data_array_1d(0 to PARALLEL_UNITS-1);
    signal pool_input_addr    : std_logic_vector(19 downto 0);
    signal pool_output_addr   : std_logic_vector(19 downto 0);
    signal pool_input_read_en : std_logic;
    signal pool_input_read_ready : std_logic;
    signal pool_output_write_en : std_logic;

    -- Activation block wires
    signal act_input_valid    : std_logic;
    signal act_input_data     : data_array_t(0 to PARALLEL_UNITS-1);
    signal act_output_valid   : std_logic;
    signal act_output_data    : data_array_t(0 to PARALLEL_UNITS-1);
    signal act_input_addr     : std_logic_vector(15 downto 0);
    signal act_output_addr    : std_logic_vector(15 downto 0);
    signal act_input_read_en  : std_logic;
    signal act_input_read_ready : std_logic;
    signal act_output_write_en: std_logic;

    -- Top-level state machine
    type top_state_t is (IDLE, CONV_LOAD, CONV_OP, POOL_OP, ACT_OP, DONE_ST, ERROR_ST);
    signal current_state, next_state : top_state_t;

    signal selected_operation : std_logic_vector(1 downto 0);

    -- Sticky done flag: latched high when operation completes, cleared on new start
    signal done_latch : std_logic;
    signal error_latch : std_logic;
    signal operation_layout_valid : std_logic;
    signal conv_weight_base, conv_bias_base, conv_output_base : integer := 0;
    signal tensor_output_base, pool_output_base : integer := 0;

    function output_dim(input_dim, kernel_size, padding, stride : integer)
        return integer is
    begin
        return (input_dim + 2 * padding - kernel_size) / stride + 1;
    end function;

    function operation_fits_ram(
        operation : std_logic_vector(1 downto 0);
        input_height, input_width : integer;
        conv_kernel, conv_stride, conv_padding, conv_in_ch, conv_out_ch : integer;
        pool_size, pool_stride, pool_channels, tensor_words, batch : integer
    ) return boolean is
        variable input_words, weight_words, bias_words, output_words : integer;
        variable out_height, out_width : integer;
        variable total_words : integer;
    begin
        if input_height < 1 or input_height > MAX_HEIGHT or
           input_width < 1 or input_width > MAX_WIDTH or
           batch < 1 or batch > MAX_BATCH_SIZE then
            return false;
        end if;

        case operation is
            when "00" =>
                out_height := output_dim(input_height, conv_kernel, conv_padding, conv_stride);
                out_width := output_dim(input_width, conv_kernel, conv_padding, conv_stride);
                if out_height < 1 or out_height > MAX_HEIGHT or
                   out_width < 1 or out_width > MAX_WIDTH then
                    return false;
                end if;
                input_words := input_height * input_width * conv_in_ch * batch;
                weight_words := conv_kernel * conv_kernel * conv_in_ch * conv_out_ch;
                bias_words := conv_out_ch;
                output_words := out_height * out_width * conv_out_ch * batch;
                total_words := input_words + weight_words + bias_words + output_words;
                return total_words <= RAM_WORDS;
            when "01" =>
                if pool_size > input_height or pool_size > input_width then
                    return false;
                end if;
                out_height := (input_height - pool_size) / pool_stride + 1;
                out_width := (input_width - pool_size) / pool_stride + 1;
                input_words := input_height * input_width * pool_channels * batch;
                output_words := out_height * out_width * pool_channels * batch;
                total_words := input_words + output_words;
                return out_height >= 1 and out_width >= 1 and total_words <= RAM_WORDS;
            when "10" =>
                input_words := tensor_words;
                total_words := input_words * 2;
                return tensor_words >= 1 and total_words <= RAM_WORDS;
            when others =>
                return false;
        end case;
    end function;

    -- Convolution RAM read sequencer
    -- Conv needs input + weight + (optionally) bias per MAC iteration.
    -- Each value has a read phase and a capture phase on the shared RAM port.
    type conv_read_phase_t is (
        PHASE_INPUT, PHASE_INPUT_CAPTURE, PHASE_READY, PHASE_DONE
    );
    signal conv_read_phase  : conv_read_phase_t;
    signal conv_data_ready  : std_logic;
    signal conv_need_bias   : std_logic;

    -- Input RAM data is sampled in PHASE_READY; both weights come from local banks.

    constant MAX_WEIGHT_CACHE_WORDS : integer :=
        MAX_KERNEL_SIZE * MAX_KERNEL_SIZE * MAX_CHANNELS * ((MAX_CHANNELS + 3) / 4);
    type weight_cache_t is array (0 to MAX_WEIGHT_CACHE_WORDS-1) of
        std_logic_vector(DATA_WIDTH-1 downto 0);
    signal weight_cache_lane0, weight_cache_lane1 : weight_cache_t;
    signal weight_cache_lane2, weight_cache_lane3 : weight_cache_t;
    signal weight_cache_q0, weight_cache_q1 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal weight_cache_q2, weight_cache_q3 : std_logic_vector(DATA_WIDTH-1 downto 0);
    signal bias_cache_lane0, bias_cache_lane1 :
        data_array_t(0 to (MAX_CHANNELS + 3) / 4 - 1);
    signal bias_cache_lane2, bias_cache_lane3 :
        data_array_t(0 to (MAX_CHANNELS + 3) / 4 - 1);
    attribute ramstyle : string;
    attribute ramstyle of bias_cache_lane0 : signal is "logic";
    attribute ramstyle of bias_cache_lane1 : signal is "logic";
    attribute ramstyle of bias_cache_lane2 : signal is "logic";
    attribute ramstyle of bias_cache_lane3 : signal is "logic";
    signal weight_load_done : std_logic;
    signal weight_load_pending0, weight_load_pending1 : std_logic;
    signal weight_load_write_bias0, weight_load_write_bias1 : std_logic;
    signal weight_load_write_lane0, weight_load_write_lane1 : integer range 0 to 3;
    signal weight_load_write_addr0, weight_load_write_addr1 :
        integer range 0 to MAX_WEIGHT_CACHE_WORDS-1;
    signal weight_load_tap :
        integer range 0 to MAX_KERNEL_SIZE * MAX_KERNEL_SIZE * MAX_CHANNELS;
    signal weight_load_linear : integer range 0 to MAX_WEIGHT_CACHE_WORDS * 4;
    signal weight_load_channel : integer range 0 to MAX_CHANNELS-1;
    signal weight_load_cache_addr : integer range 0 to MAX_WEIGHT_CACHE_WORDS;
    signal bias_load_channel : integer range 0 to MAX_CHANNELS;
    signal weight_load_request, weight_load_is_bias : std_logic;
    signal weight_load_source_addr : integer range 0 to RAM_WORDS-1;
    signal weight_load_target_addr : integer range 0 to MAX_WEIGHT_CACHE_WORDS-1;
    signal weight_load_target_lane : integer range 0 to 3;
    signal conv_weight_tap_count : integer range 1 to MAX_KERNEL_SIZE * MAX_KERNEL_SIZE * MAX_CHANNELS;

    -- Pooling and activation RAM read pipelines (both two clocks on Port B).
    signal pool_read_pending : std_logic;
    signal pool_read_pending_d : std_logic;
    signal act_read_pending  : std_logic;
    signal act_read_pending_d : std_logic;

    -- Both paths process full-width RAM words; activation arbitrates its reads
    -- against output writes on the shared single-port accelerator interface.
begin

    -- =========================================================================
    -- Configuration record setup
    -- =========================================================================
    conv_config.kernel_size     <= conv_kernel_size;
    conv_config.stride          <= conv_stride;
    conv_config.padding         <= conv_padding;
    conv_config.input_channels  <= conv_input_channels;
    conv_config.output_channels <= conv_output_channels;

    pooling_config.pool_size <= pool_size;
    pooling_config.stride    <= pool_stride;
    pooling_config.pool_type <= pool_type;
    pooling_config.channels  <= pool_channels;

    operation_layout_valid <= '1' when configuration_valid = '1' and
        operation_fits_ram(operation_select, frame_height, frame_width,
            conv_kernel_size, conv_stride, conv_padding,
            conv_input_channels, conv_output_channels,
            pool_size, pool_stride, pool_channels, tensor_size, batch_size)
        else '0';

    conv_weight_base <= frame_height * frame_width * conv_input_channels * batch_size;
    conv_bias_base <= conv_weight_base +
        conv_kernel_size * conv_kernel_size * conv_input_channels * conv_output_channels;
    conv_output_base <= conv_bias_base + conv_output_channels;
    conv_weight_tap_count <= conv_kernel_size * conv_kernel_size * conv_input_channels;
    pool_output_base <= frame_height * frame_width * pool_channels * batch_size;
    tensor_output_base <= tensor_size;

    -- =========================================================================
    -- Component instantiations
    -- =========================================================================
    conv_inst: convolution_block
        generic map (
            INPUT_HEIGHT => INPUT_HEIGHT,
            INPUT_WIDTH  => INPUT_WIDTH
        )
        port map (
            clk            => clk,
            rst            => rst,
            start          => conv_start,
            done           => conv_done,
            ready          => conv_ready,
            config         => conv_config,
            batch_size     => batch_size,
            frame_height   => frame_height,
            frame_width    => frame_width,
            input_valid    => conv_input_valid,
            input_data     => conv_input_data,
            input_addr     => conv_input_addr,
            input_read_en  => conv_input_read_en,
            weight_valid   => conv_weight_valid,
            weight_data    => conv_weight_data,
            weight_data_lane1 => conv_weight_data_lane1,
            weight_data_lane2 => conv_weight_data_lane2,
            weight_data_lane3 => conv_weight_data_lane3,
            weight_addr    => conv_weight_addr,
            weight_read_en => conv_weight_read_en,
            bias_valid     => conv_bias_valid,
            bias_data      => conv_bias_data,
            bias_data_lane1 => conv_bias_data_lane1,
            bias_data_lane2 => conv_bias_data_lane2,
            bias_data_lane3 => conv_bias_data_lane3,
            bias_addr      => conv_bias_addr,
            bias_read_en   => conv_bias_read_en,
            output_valid   => conv_output_valid,
            output_data    => conv_output_data,
            output_addr    => conv_output_addr,
            output_write_en=> conv_output_write_en
        );

    pool_inst: pooling_block
        generic map (
            INPUT_HEIGHT      => INPUT_HEIGHT,
            INPUT_WIDTH       => INPUT_WIDTH,
            PARALLEL_CHANNELS => PARALLEL_UNITS
        )
        port map (
            clk              => clk,
            rst              => rst,
            start            => pool_start,
            done             => pool_done,
            ready            => pool_ready,
            busy             => pool_busy,
            config           => pooling_config,
            batch_size       => batch_size,
            frame_height     => frame_height,
            frame_width      => frame_width,
            input_valid      => pool_input_valid,
            input_data       => pool_input_data,
            input_addr       => pool_input_addr,
            input_read_en    => pool_input_read_en,
            input_read_ready => pool_input_read_ready,
            output_valid     => pool_output_valid,
            output_data      => pool_output_data,
            output_addr      => pool_output_addr,
            output_write_en  => pool_output_write_en
        );

    act_inst: activation_block
        generic map (
            PIPELINE_STAGES => 3,
            PARALLEL_UNITS  => PARALLEL_UNITS
        )
        port map (
            clk              => clk,
            rst              => rst,
            start            => act_start,
            done             => act_done,
            ready            => act_ready,
            busy             => act_busy,
            activation_type  => activation_type,
            tensor_size      => tensor_size,
            alpha            => alpha,
            input_valid      => act_input_valid,
            input_data       => act_input_data,
            input_addr       => act_input_addr,
            input_read_en    => act_input_read_en,
            input_read_ready => act_input_read_ready,
            output_valid     => act_output_valid,
            output_data      => act_output_data,
            output_addr      => act_output_addr,
            output_write_en  => act_output_write_en
        );

    -- =========================================================================
    -- Top-level state machine
    -- =========================================================================
    process(clk, rst)
    begin
        if rst = '1' then
            current_state      <= IDLE;
            selected_operation <= "00";
            done_latch         <= '0';
            error_latch        <= '0';
        elsif rising_edge(clk) then
            current_state <= next_state;

            if current_state = IDLE and enable = '1' and start_operation = '1' then
                selected_operation <= operation_select;
                done_latch         <= '0';  -- Clear done on new operation start
                error_latch        <= '0';
            end if;

            -- Latch completion for both successful and rejected commands.
            if (next_state = DONE_ST or next_state = ERROR_ST) and
               current_state /= DONE_ST and current_state /= ERROR_ST then
                done_latch <= '1';
            end if;

            if next_state = ERROR_ST and current_state = IDLE then
                error_latch <= '1';
            end if;
        end if;
    end process;

    process(current_state, enable, start_operation, operation_select,
            configuration_valid, operation_layout_valid,
            weight_load_done, conv_done, pool_done, act_done)
    begin
        next_state <= current_state;
        case current_state is
            when IDLE =>
                if enable = '1' and start_operation = '1' then
                    if configuration_valid = '0' or operation_layout_valid = '0' then
                        next_state <= ERROR_ST;
                    else
                        case operation_select is
                            when "00"   => next_state <= CONV_LOAD;
                            when "01"   => next_state <= POOL_OP;
                            when "10"   => next_state <= ACT_OP;
                            when others => next_state <= ERROR_ST;
                        end case;
                    end if;
                end if;
            when CONV_LOAD =>
                if weight_load_done = '1' then next_state <= CONV_OP; end if;
            when CONV_OP =>
                if conv_done = '1' then next_state <= DONE_ST; end if;
            when POOL_OP =>
                if pool_done = '1' then next_state <= DONE_ST; end if;
            when ACT_OP =>
                if act_done = '1' then next_state <= DONE_ST; end if;
            when DONE_ST =>
                next_state <= IDLE;
            when ERROR_ST =>
                next_state <= IDLE;
            when others =>
                next_state <= IDLE;
        end case;
    end process;

    -- Start pulses: fire once on state entry
    conv_start <= '1' when current_state = CONV_LOAD and next_state = CONV_OP else '0';
    pool_start <= '1' when current_state = IDLE and next_state = POOL_OP else '0';
    act_start  <= '1' when current_state = IDLE and next_state = ACT_OP  else '0';

    -- Port B is single-operation-per-cycle: output writes take priority, so
    -- only issue pooling/activation input reads when no output write is pending.
    pool_input_read_ready <= '0' when pool_output_write_en = '1' else '1';
    act_input_read_ready <= '0' when act_output_write_en = '1' else '1';

    -- =========================================================================
    -- Hold each RAM address through an explicit capture phase. The M10K read
    -- data is registered, so advancing the address on the capture edge can
    -- otherwise make the sampled value depend on the RAM implementation.
    -- =========================================================================
    conv_need_bias <= conv_bias_read_en;
    conv_data_ready <= '1' when conv_read_phase = PHASE_READY else '0';

    process(clk, rst)
    begin
        if rst = '1' then
            conv_read_phase       <= PHASE_DONE;
        elsif rising_edge(clk) then
            if current_state /= CONV_OP or conv_input_read_en = '0' then
                conv_read_phase <= PHASE_DONE;
            else
                case conv_read_phase is
                    when PHASE_DONE =>
                        conv_read_phase <= PHASE_INPUT;
                    when PHASE_INPUT =>
                        conv_read_phase <= PHASE_INPUT_CAPTURE;
                    when PHASE_INPUT_CAPTURE =>
                        conv_read_phase <= PHASE_READY;
                    when PHASE_READY =>
                        -- The RAM's registered address/output pipeline is now
                        -- full. Consume this word and issue the next address on
                        -- the following cycle instead of idling between reads.
                        conv_read_phase <= PHASE_INPUT;
                end case;
            end if;
        end if;
    end process;

    -- The Port-B RAM output is valid in PHASE_READY and is sampled by the
    -- convolution block on that phase's active edge.
    conv_input_data  <= ram_q_i;
    conv_weight_data <= weight_cache_q0;
    conv_weight_data_lane1 <= weight_cache_q1;
    conv_weight_data_lane2 <= weight_cache_q2;
    conv_weight_data_lane3 <= weight_cache_q3;
    conv_bias_data <= bias_cache_lane0(to_integer(unsigned(conv_bias_addr)));
    conv_bias_data_lane1 <= bias_cache_lane1(to_integer(unsigned(conv_bias_addr)));
    conv_bias_data_lane2 <= bias_cache_lane2(to_integer(unsigned(conv_bias_addr)));
    conv_bias_data_lane3 <= bias_cache_lane3(to_integer(unsigned(conv_bias_addr)));
    conv_input_valid  <= conv_data_ready;
    conv_weight_valid <= conv_data_ready;
    conv_bias_valid   <= conv_data_ready and conv_need_bias;

    weight_load_request <= '1' when current_state = CONV_LOAD and
        (weight_load_tap < conv_weight_tap_count or
         bias_load_channel < conv_output_channels) else '0';
    weight_load_is_bias <= '1' when weight_load_tap >= conv_weight_tap_count else '0';
    weight_load_source_addr <= conv_weight_base + weight_load_linear
        when weight_load_is_bias = '0' else conv_bias_base + bias_load_channel;
    weight_load_target_addr <= weight_load_cache_addr
        when weight_load_is_bias = '0' else bias_load_channel / 4;
    weight_load_target_lane <= weight_load_channel mod 4
        when weight_load_is_bias = '0' else bias_load_channel mod 4;

    -- Synchronous read from both local weight banks. The input RAM and these
    -- two banks are read together during the input-fetch phases.
    process(clk)
    begin
        if rising_edge(clk) then
            if current_state = CONV_OP and conv_weight_read_en = '1' then
                weight_cache_q0 <= weight_cache_lane0(
                    to_integer(unsigned(conv_weight_addr)));
                weight_cache_q1 <= weight_cache_lane1(
                    to_integer(unsigned(conv_weight_addr)));
                weight_cache_q2 <= weight_cache_lane2(
                    to_integer(unsigned(conv_weight_addr)));
                weight_cache_q3 <= weight_cache_lane3(
                    to_integer(unsigned(conv_weight_addr)));
            end if;
        end if;
    end process;

    -- Stream weights from the uploaded tile into even/odd output-channel
    -- banks. The main Port-B read pipeline is two clocks, so destination
    -- metadata is delayed alongside each request before committing the word.
    process(clk, rst)
    begin
        if rst = '1' then
            weight_load_done <= '0';
            weight_load_pending0 <= '0';
            weight_load_pending1 <= '0';
            weight_load_write_bias0 <= '0';
            weight_load_write_bias1 <= '0';
            weight_load_write_lane0 <= 0;
            weight_load_write_lane1 <= 0;
            weight_load_write_addr0 <= 0;
            weight_load_write_addr1 <= 0;
            weight_load_tap <= 0;
            weight_load_linear <= 0;
            weight_load_channel <= 0;
            weight_load_cache_addr <= 0;
            bias_load_channel <= 0;
        elsif rising_edge(clk) then
            if current_state /= CONV_LOAD then
                weight_load_done <= '0';
                weight_load_pending0 <= '0';
                weight_load_pending1 <= '0';
                weight_load_tap <= 0;
                weight_load_linear <= 0;
                weight_load_channel <= 0;
                weight_load_cache_addr <= 0;
                bias_load_channel <= 0;
            else
                weight_load_pending1 <= weight_load_pending0;
                weight_load_write_bias1 <= weight_load_write_bias0;
                weight_load_write_lane1 <= weight_load_write_lane0;
                weight_load_write_addr1 <= weight_load_write_addr0;
                weight_load_pending0 <= weight_load_request;

                if weight_load_request = '1' then
                    weight_load_write_bias0 <= weight_load_is_bias;
                    weight_load_write_lane0 <= weight_load_target_lane;
                    weight_load_write_addr0 <= weight_load_target_addr;

                    if weight_load_is_bias = '0' then
                        weight_load_linear <= weight_load_linear + 1;
                        if weight_load_channel + 1 >= conv_output_channels then
                            weight_load_channel <= 0;
                            weight_load_tap <= weight_load_tap + 1;
                        else
                            weight_load_channel <= weight_load_channel + 1;
                        end if;
                            if weight_load_channel mod 4 = 3 or
                           weight_load_channel + 1 >= conv_output_channels then
                            weight_load_cache_addr <= weight_load_cache_addr + 1;
                        end if;
                    else
                        bias_load_channel <= bias_load_channel + 1;
                    end if;
                end if;

                if weight_load_pending1 = '1' then
                    if weight_load_write_bias1 = '1' then
                        case weight_load_write_lane1 is
                            when 0 => bias_cache_lane0(weight_load_write_addr1) <= ram_q_i;
                            when 1 => bias_cache_lane1(weight_load_write_addr1) <= ram_q_i;
                            when 2 => bias_cache_lane2(weight_load_write_addr1) <= ram_q_i;
                            when others => bias_cache_lane3(weight_load_write_addr1) <= ram_q_i;
                        end case;
                    else
                        case weight_load_write_lane1 is
                            when 0 => weight_cache_lane0(weight_load_write_addr1) <= ram_q_i;
                            when 1 => weight_cache_lane1(weight_load_write_addr1) <= ram_q_i;
                            when 2 => weight_cache_lane2(weight_load_write_addr1) <= ram_q_i;
                            when others => weight_cache_lane3(weight_load_write_addr1) <= ram_q_i;
                        end case;
                    end if;
                end if;

                if weight_load_tap >= conv_weight_tap_count and
                   bias_load_channel >= conv_output_channels and
                   weight_load_pending0 = '0' and weight_load_pending1 = '0' then
                    weight_load_done <= '1';
                end if;
            end if;
        end if;
    end process;

    -- =========================================================================
    -- Pooling RAM data pipeline (1 cycle read latency)
    -- =========================================================================
    process(clk, rst)
    begin
        if rst = '1' then
            pool_read_pending <= '0';
            pool_read_pending_d <= '0';
            pool_input_valid  <= '0';
            for i in 0 to PARALLEL_UNITS-1 loop
                pool_input_data(i) <= (others => '0');
            end loop;
        elsif rising_edge(clk) then
            pool_input_valid  <= '0';
            pool_read_pending_d <= pool_read_pending;
            pool_read_pending <= '0';

            if current_state = POOL_OP and pool_input_read_en = '1' then
                pool_read_pending <= '1';
            end if;

            -- Port B registers address and output; capture each granted read
            -- after the second pending stage.
            if pool_read_pending_d = '1' then
                pool_input_valid <= '1';
                pool_input_data(0) <= ram_q_i;
            end if;
        end if;
    end process;

    -- =========================================================================
    -- Activation RAM data pipeline (2 cycle read latency).
    -- =========================================================================
    process(clk, rst)
    begin
        if rst = '1' then
            act_read_pending <= '0';
            act_read_pending_d <= '0';
            act_input_valid  <= '0';
            for i in 0 to PARALLEL_UNITS-1 loop
                act_input_data(i) <= (others => '0');
            end loop;
        elsif rising_edge(clk) then
            act_input_valid  <= '0';
            act_read_pending_d <= act_read_pending;
            act_read_pending <= '0';

            if current_state = ACT_OP and act_input_read_en = '1' then
                act_read_pending <= '1';
            end if;

            -- Port B registers both the address and output, so its read latency
            -- is two clocks. Capture the RAM word on the matching delayed request.
            if act_read_pending_d = '1' then
                act_input_valid <= '1';
                act_input_data(0) <= ram_q_i;
            end if;
        end if;
    end process;

    -- =========================================================================
    -- RAM Address/Data Mux: drive port B read and write
    -- =========================================================================
    process(current_state,
            conv_read_phase, conv_input_addr, weight_load_source_addr,
            conv_input_read_en,
            conv_output_write_en, conv_output_addr, conv_output_data,
            pool_input_addr, pool_input_read_en,
            pool_output_write_en, pool_output_addr, pool_output_data,
            act_input_addr, act_input_read_en,
            act_output_write_en, act_output_addr, act_output_data,
            conv_weight_base, conv_bias_base, conv_output_base,
            pool_output_base, tensor_output_base)
    begin
        -- Defaults: no read, no write
        ram_rdaddress_o <= (others => '0');
        ram_wraddress_o <= (others => '0');
        ram_data_o      <= (others => '0');
        ram_wren_o      <= '0';

        case current_state is
            when CONV_LOAD =>
                ram_rdaddress_o <= std_logic_vector(
                    to_unsigned(weight_load_source_addr, 16));
            -- =============================================================
            when CONV_OP =>
                -- Read address mux based on sequencer phase
                case conv_read_phase is
                    when PHASE_INPUT | PHASE_INPUT_CAPTURE =>
                        ram_rdaddress_o <= std_logic_vector(
                            unsigned(conv_input_addr));
                    when others =>
                        null;
                end case;

                -- Write: conv output result
                if conv_output_write_en = '1' then
                    ram_wren_o <= '1';
                    ram_wraddress_o <= std_logic_vector(
                        unsigned(conv_output_addr) + to_unsigned(conv_output_base, 16));
                    ram_data_o <= conv_output_data;
                end if;

            -- =============================================================
            when POOL_OP =>
                if pool_input_read_en = '1' then
                    ram_rdaddress_o <= std_logic_vector(
                        resize(unsigned(pool_input_addr), 16));
                end if;

                if pool_output_write_en = '1' then
                    ram_wren_o <= '1';
                    ram_wraddress_o <= std_logic_vector(
                        resize(unsigned(pool_output_addr), 16) + to_unsigned(pool_output_base, 16));
                    ram_data_o <= pool_output_data(0);
                end if;

            -- =============================================================
            when ACT_OP =>
                if act_input_read_en = '1' then
                    ram_rdaddress_o <= std_logic_vector(
                        unsigned(act_input_addr));
                end if;

                if act_output_write_en = '1' then
                    ram_wren_o <= '1';
                    ram_wraddress_o <= std_logic_vector(
                        unsigned(act_output_addr) + to_unsigned(tensor_output_base, 16));
                    ram_data_o <= act_output_data(0);
                end if;

            -- =============================================================
            when others =>
                null;
        end case;
    end process;

    -- =========================================================================
    -- Status outputs
    -- =========================================================================
    -- Use sticky done_latch so software can observe it (the raw conv_done/
    -- pool_done/act_done signals are only 1-clock pulses)
    operation_done <= done_latch;

    operation_busy <= '1' when current_state /= IDLE and current_state /= DONE_ST and
                               current_state /= ERROR_ST else '0';
    operation_error <= error_latch;
    current_operation <= selected_operation;

end behavioral;
