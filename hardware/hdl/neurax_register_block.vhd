library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.neurax_register_pkg.all;
use work.accel_types.all;

entity neurax_register_block is
    generic (
        g_WIDTH      : natural := 32;
        g_ADDR_WIDTH : natural := 4;
        g_DATA_ADDR_WIDTH : natural := 16;
        g_FRAME_HEIGHT : natural := 100;
        g_FRAME_WIDTH  : natural := 100
    );

    port (
        clk_i         : in  std_logic;
        rst_i         : in  std_logic;

        ------ Avalon MM Slave Interface ------
        avs_chipselect_i    : in  std_logic;
        avs_address_i       : in  std_logic_vector(g_ADDR_WIDTH-1 downto 0);
        avs_read_i          : in  std_logic;
        avs_readdata_o      : out std_logic_vector(g_WIDTH-1 downto 0);
        avs_readdatavalid_o : out std_logic;
        avs_write_i         : in  std_logic;
        avs_writedata_i     : in  std_logic_vector(g_WIDTH-1 downto 0);
        avs_byteenable_i    : in  std_logic_vector((g_WIDTH/8)-1 downto 0);
        avs_waitrequest_o   : out std_logic;


        ------ Neurax Register Interface ------
        neurax_enable_o           : out std_logic;
        neurax_operation_select_o : out std_logic_vector(1 downto 0);
        neurax_start_operation_o  : out std_logic;
        neurax_configuration_valid_o : out std_logic;
        neurax_frame_height_o        : out integer range 1 to MAX_HEIGHT;
        neurax_frame_width_o         : out integer range 1 to MAX_WIDTH;
        -- Convolution parameters
        neurax_conv_kernel_size_o     : out integer range 1 to MAX_KERNEL_SIZE;
        neurax_conv_stride_o          : out integer range 1 to 4;
        neurax_conv_padding_o         : out integer range 0 to MAX_KERNEL_SIZE/2;
        neurax_conv_input_channels_o  : out integer range 1 to MAX_CHANNELS;
        neurax_conv_output_channels_o : out integer range 1 to MAX_CHANNELS;
        -- Pooling parameters
        neurax_pool_size_o     : out integer range 1 to MAX_POOL_SIZE;
        neurax_pool_stride_o   : out integer range 1 to MAX_POOL_SIZE;
        neurax_pool_type_o     : out pooling_type_t;
        neurax_pool_channels_o : out integer range 1 to MAX_CHANNELS;
        -- Activation parameters
        neurax_activation_type_o : out activation_type_t;
        neurax_tensor_size_o     : out integer range 1 to MAX_TENSOR_SIZE;
        neurax_alpha_o           : out std_logic_vector(DATA_WIDTH-1 downto 0);
        -- Common parameters
        neurax_batch_size_o : out integer range 1 to MAX_BATCH_SIZE;
        -- Data interfaces
        neurax_input_valid_o  : out std_logic;
        neurax_input_ready_i : in  std_logic;
        -- Weight interface
        neurax_weight_valid_o : out std_logic;
        neurax_weight_ready_i : in  std_logic;
        -- Bias interface
        neurax_bias_valid_o   : out std_logic;
        neurax_bias_ready_i   : in  std_logic;
        -- Output interface
        neurax_output_valid_i : in  std_logic;
        neurax_output_ready_o : out std_logic;
        -- Status signals
        neurax_operation_done_i : in  std_logic;
        neurax_operation_busy_i : in  std_logic;
        neurax_operation_error_i : in  std_logic;
        neurax_current_operation_i : in  std_logic_vector(1 downto 0);

        neurax_data_start_o          : out std_logic;
        neurax_data_start_addr_o     : out std_logic_vector(g_DATA_ADDR_WIDTH-1 downto 0);
        neurax_data_length_o         : out std_logic_vector(g_DATA_ADDR_WIDTH-1 downto 0);
        neurax_data_wr_reset_req_o   : out std_logic;
        neurax_data_wr_reset_ack_i   : in  std_logic;
        neurax_data_busy_i           : in std_logic;
        neurax_data_done_i           : in std_logic;
        neurax_data_error_i          : in std_logic
    );

end neurax_register_block;

architecture arch of neurax_register_block is
    subtype t_word is std_logic_vector((g_WIDTH - 1) downto 0);
    type memory_t is array(natural range <>) of t_word;
    signal ram : memory_t(0 to 2 ** g_ADDR_WIDTH - 1) := (others => (others => '0'));
    signal read_data_valid : std_logic;
    signal debug_cycle_counter : unsigned(31 downto 0) := (others => '0');
    signal debug_operation_busy_d : std_logic := '0';

    --- Helper functions ---
    -- Convert integer to pooling_type_t
    function int_to_pooling_type(int_val : integer) return pooling_type_t is
    begin
        case int_val is
            when c_POOL_OP_MAX     => return MAX_POOL;
            when c_POOL_OP_AVERAGE => return AVERAGE_POOL;
            when c_POOL_OP_MIN     => return MIN_POOL;
            when c_POOL_OP_SUM     => return SUM_POOL;
            when others            => return MAX_POOL; -- Safe default
        end case;
    end function;

    -- Convert integer to activation_type_t
    function int_to_activation_type(int_val : integer) return activation_type_t is
    begin
        case int_val is
            when c_ACTIVATION_RELU       => return RELU;
            when c_ACTIVATION_SIGMOID    => return SIGMOID;
            when c_ACTIVATION_TANH       => return TANH;
            when c_ACTIVATION_LINEAR     => return LINEAR;
            when c_ACTIVATION_LEAKY_RELU => return LEAKY_RELU;
            when c_ACTIVATION_ELU        => return ELU;
            when others                  => return RELU; -- Safe default
        end case;
    end function;

    -- Limit range function
    function limit_range(reg_val : std_logic_vector; min_val : integer; max_val : integer) return integer is
        variable int_val : integer;
    begin
        int_val := to_integer(unsigned(reg_val));
        if int_val < min_val or int_val = 0 then
            return min_val; -- Clamp to minimum (treat 0 as minimum)
        elsif int_val > max_val then
            return max_val; -- Clamp to maximum
        else
            return int_val;
        end if;
    end function;

    function configuration_is_valid(
        operation : std_logic_vector(1 downto 0);
        conv0, conv1, pool_cfg, activation_cfg, batch_cfg : std_logic_vector(31 downto 0)
    ) return boolean is
        variable kernel_size, stride, padding : integer;
        variable input_channels, output_channels : integer;
        variable pool_size, pool_stride, pool_type, pool_channels : integer;
        variable activation_type, tensor_size, batch_size : integer;
    begin
        batch_size := to_integer(unsigned(batch_cfg(t_BATCH_SIZE)));
        if batch_size < 1 or batch_size > MAX_BATCH_SIZE then
            return false;
        end if;

        case operation is
            when "00" =>
                kernel_size := to_integer(unsigned(conv0(t_CONV_KERNEL_SIZE)));
                padding := to_integer(unsigned(conv0(t_CONV_PADDING)));
                stride := to_integer(unsigned(conv0(t_CONV_STRIDE)));
                input_channels := to_integer(unsigned(conv1(t_CONV_INPUT_CHANNELS)));
                output_channels := to_integer(unsigned(conv1(t_CONV_OUTPUT_CHANNELS)));
                return kernel_size >= 1 and kernel_size <= MAX_KERNEL_SIZE and
                       stride >= 1 and stride <= 4 and
                       padding <= MAX_KERNEL_SIZE/2 and
                       input_channels >= 1 and input_channels <= MAX_CHANNELS and
                       output_channels >= 1 and output_channels <= MAX_CHANNELS;
            when "01" =>
                pool_size := to_integer(unsigned(pool_cfg(t_POOL_SIZE)));
                pool_stride := to_integer(unsigned(pool_cfg(t_POOL_STRIDE)));
                pool_type := to_integer(unsigned(pool_cfg(t_POOL_TYPE)));
                pool_channels := to_integer(unsigned(pool_cfg(t_POOL_CHANNELS)));
                return pool_size >= 1 and pool_size <= MAX_POOL_SIZE and
                       pool_stride >= 1 and pool_stride <= MAX_POOL_SIZE and
                       pool_type <= c_POOL_OP_SUM and
                       pool_channels >= 1 and pool_channels <= MAX_CHANNELS;
            when "10" =>
                activation_type := to_integer(unsigned(activation_cfg(t_ACTIVATION_TYPE)));
                tensor_size := to_integer(unsigned(activation_cfg(t_ACTIVATION_TENSOR_SIZE)));
                return activation_type <= c_ACTIVATION_ELU and
                       tensor_size >= 1 and tensor_size <= MAX_TENSOR_SIZE;
            when others =>
                return false;
        end case;
    end function;

begin
    --- Write process
    process(clk_i, rst_i)
        variable reset_ram : memory_t(0 to 2 ** g_ADDR_WIDTH - 1);
    begin
        if rst_i = '1' then
            reset_ram := (others => (others => '0'));
            reset_ram(to_integer(c_REG_READ_ONLY)) := c_MAGIC_NUMBER;
            reset_ram(to_integer(c_REG_CONFIG)) :=
                std_logic_vector(to_unsigned(g_FRAME_HEIGHT, 16)) &
                std_logic_vector(to_unsigned(g_FRAME_WIDTH, 16));
            ram <= reset_ram;
            debug_cycle_counter <= (others => '0');
            debug_operation_busy_d <= '0';
        elsif rising_edge(clk_i) then
            debug_operation_busy_d <= neurax_operation_busy_i;

            -- Update register values
            ram(to_integer(c_REG_STATUS))(c_STATUS_DONE) <= neurax_operation_done_i;
            ram(to_integer(c_REG_STATUS))(c_STATUS_BUSY) <= neurax_operation_busy_i;
            ram(to_integer(c_REG_STATUS))(c_STATUS_ERROR) <= neurax_operation_error_i;
            ram(to_integer(c_REG_STATUS))(t_STATUS_CURRENT_OPERATION) <= neurax_current_operation_i;
            ram(to_integer(c_REG_STATUS))(c_STATUS_WEIGHT_READY) <= neurax_weight_ready_i;
            ram(to_integer(c_REG_STATUS))(c_STATUS_BIAS_READY) <= neurax_bias_ready_i;
            ram(to_integer(c_REG_STATUS))(c_STATUS_OUTPUT_VALID) <= neurax_output_valid_i;
            ram(to_integer(c_REG_STATUS))(c_STATUS_INPUT_READY) <= neurax_input_ready_i;

            ram(to_integer(c_REG_DATA_SC))(c_DATA_SC_DONE) <= neurax_data_done_i;
            ram(to_integer(c_REG_DATA_SC))(c_DATA_SC_BUSY) <= neurax_data_busy_i;
            ram(to_integer(c_REG_DATA_SC))(c_DATA_SC_READ_ERROR) <= neurax_data_error_i;

            -- Count accelerator-active clock cycles and expose the last
            -- operation's count through the read-only DEBUG_CYCLES register.
            if neurax_operation_busy_i = '1' then
                if debug_operation_busy_d = '0' then
                    debug_cycle_counter <= to_unsigned(1, debug_cycle_counter'length);
                    ram(to_integer(c_REG_DEBUG_CYCLES)) <= x"00000001";
                else
                    debug_cycle_counter <= debug_cycle_counter + 1;
                    ram(to_integer(c_REG_DEBUG_CYCLES)) <=
                        std_logic_vector(debug_cycle_counter + 1);
                end if;
            elsif debug_operation_busy_d = '1' then
                ram(to_integer(c_REG_DEBUG_CYCLES)) <=
                    std_logic_vector(debug_cycle_counter);
            end if;

            -- Self-clear the START bit once the data FSM has accepted the command.
            -- This makes CONTROL.START behave like a one-cycle pulse instead of a
            -- software-latched level that can retrigger the read FSM indefinitely.
            if neurax_data_busy_i = '1' then
                ram(to_integer(c_REG_DATA_SC))(c_DATA_SC_START) <= '0';
            end if;

            if avs_chipselect_i = '1' and avs_write_i = '1' then
                if unsigned(avs_address_i) < 2**g_ADDR_WIDTH and 
                   unsigned(avs_address_i) /= c_REG_READ_ONLY and
                         unsigned(avs_address_i) /= c_REG_STATUS and
                         unsigned(avs_address_i) /= c_REG_DEBUG_CYCLES then
                    -- Valid address range
                    for i in 0 to (g_WIDTH/8 - 1) loop
                        if avs_byteenable_i(i) = '1' then
                            -- DATA_SC bits 0/1 and 4 are hardware-owned; software may
                            -- write the reset request and START command only.
                            if unsigned(avs_address_i) = c_REG_DATA_SC and i = 0 then
                                ram(to_integer(c_REG_DATA_SC))(7 downto 5) <= avs_writedata_i(7 downto 5);
                                ram(to_integer(c_REG_DATA_SC))(3 downto 2) <= avs_writedata_i(3 downto 2);
                            else
                                ram(to_integer(unsigned(avs_address_i)))(i*8 + 7 downto i*8) <= avs_writedata_i(i*8 + 7 downto i*8);
                            end if;
                        end if;
                    end loop;
                end if;
            end if;

            -- The data interface acknowledges the request only when its source
            -- FSM is idle, after the write pointer has been reset.
            if neurax_data_wr_reset_ack_i = '1' then
                ram(to_integer(c_REG_DATA_SC))(c_DATA_SC_WR_RESET) <= '0';
                ram(to_integer(c_REG_DATA_SC))(c_DATA_SC_WR_RESET_ACK) <= '1';
            end if;
        end if;
    end process;
    
    --- Read process
    process(clk_i, rst_i)
    begin
        if rst_i = '1' then
            avs_readdata_o <= (others => '0');
            read_data_valid <= '0';
        elsif rising_edge(clk_i) then
            if avs_chipselect_i = '1' and avs_read_i = '1' then
                if unsigned(avs_address_i) < 2**g_ADDR_WIDTH then
                    avs_readdata_o <= ram(to_integer(unsigned(avs_address_i)));
                    read_data_valid <= '1';
                else
                    -- Address out of range
                    avs_readdata_o <= INVALID_READ_DATA;
                    read_data_valid <= '0';
                end if;
            else
                read_data_valid <= '0';  -- Clear when not reading
            end if;
        end if;
    end process;
                    
                    
    --- Avalon MM Slave Interface ---
    avs_waitrequest_o <= '0'; -- Always ready
    avs_readdatavalid_o <= read_data_valid;

    --- Neurax Register Interface ---
    -- Command signals
    neurax_enable_o <= ram(to_integer(c_REG_CMD))(c_CMD_ENABLE);
    neurax_operation_select_o <= ram(to_integer(c_REG_CMD))(t_CMD_OPERATION_SELECT);
    neurax_start_operation_o <= ram(to_integer(c_REG_CMD))(c_CMD_START_OPERATION);
    neurax_configuration_valid_o <= '1' when configuration_is_valid(
        ram(to_integer(c_REG_CMD))(t_CMD_OPERATION_SELECT),
        ram(to_integer(c_REG_CONV_CONFIG_0)),
        ram(to_integer(c_REG_CONV_CONFIG_1)),
        ram(to_integer(c_REG_POOL_CONFIG)),
        ram(to_integer(c_REG_ACTIVATION_CONFIG)),
        ram(to_integer(c_REG_BATCH_SIZE))) else '0';
    neurax_frame_height_o <= limit_range(
        ram(to_integer(c_REG_CONFIG))(31 downto 16), 1, MAX_HEIGHT);
    neurax_frame_width_o <= limit_range(
        ram(to_integer(c_REG_CONFIG))(15 downto 0), 1, MAX_WIDTH);
    neurax_weight_valid_o <= ram(to_integer(c_REG_CMD))(c_CMD_WEIGHT_VALID);
    neurax_bias_valid_o <= ram(to_integer(c_REG_CMD))(c_CMD_BIAS_VALID);

    -- Status signals
    neurax_input_valid_o <= ram(to_integer(c_REG_STATUS))(c_STATUS_INPUT_VALID);
    neurax_output_ready_o <= ram(to_integer(c_REG_STATUS))(c_STATUS_OUTPUT_READY);

    neurax_conv_kernel_size_o <= limit_range(ram(to_integer(c_REG_CONV_CONFIG_0))(t_CONV_KERNEL_SIZE), 1, MAX_KERNEL_SIZE);
    neurax_conv_stride_o <= limit_range(ram(to_integer(c_REG_CONV_CONFIG_0))(t_CONV_STRIDE), 1, 4);
    neurax_conv_padding_o <= limit_range(ram(to_integer(c_REG_CONV_CONFIG_0))(t_CONV_PADDING), 0, MAX_KERNEL_SIZE/2);

    -- Add missing convolution parameters
    neurax_conv_input_channels_o <= limit_range(ram(to_integer(c_REG_CONV_CONFIG_1))(t_CONV_INPUT_CHANNELS), 1, MAX_CHANNELS);
    neurax_conv_output_channels_o <= limit_range(ram(to_integer(c_REG_CONV_CONFIG_1))(t_CONV_OUTPUT_CHANNELS), 1, MAX_CHANNELS);

    -- Pooling parameters
    neurax_pool_size_o <= limit_range(ram(to_integer(c_REG_POOL_CONFIG))(t_POOL_SIZE), 1, MAX_POOL_SIZE);
    neurax_pool_stride_o <= limit_range(ram(to_integer(c_REG_POOL_CONFIG))(t_POOL_STRIDE), 1, MAX_POOL_SIZE);
    neurax_pool_type_o <= int_to_pooling_type(to_integer(unsigned(ram(to_integer(c_REG_POOL_CONFIG))(t_POOL_TYPE))));
    neurax_pool_channels_o <= limit_range(ram(to_integer(c_REG_POOL_CONFIG))(t_POOL_CHANNELS), 1, MAX_CHANNELS);

    -- Activation parameters
    neurax_activation_type_o <= int_to_activation_type(to_integer(unsigned(ram(to_integer(c_REG_ACTIVATION_CONFIG))(t_ACTIVATION_TYPE))));
    neurax_tensor_size_o <= limit_range(ram(to_integer(c_REG_ACTIVATION_CONFIG))(t_ACTIVATION_TENSOR_SIZE), 1, MAX_TENSOR_SIZE);
    neurax_alpha_o <= ram(to_integer(c_REG_ACTIVATION_ALPHA))(DATA_WIDTH-1 downto 0);

    -- Batch size
    neurax_batch_size_o <= limit_range(ram(to_integer(c_REG_BATCH_SIZE))(t_BATCH_SIZE), 1, MAX_BATCH_SIZE);

    -- Data interface
    neurax_data_start_o <= ram(to_integer(c_REG_DATA_SC))(c_DATA_SC_START);
    neurax_data_wr_reset_req_o <= ram(to_integer(c_REG_DATA_SC))(c_DATA_SC_WR_RESET);
    neurax_data_start_addr_o <= ram(to_integer(c_REG_DATA_READ))(t_DATA_READ_START_ADDR);
    neurax_data_length_o <= ram(to_integer(c_REG_DATA_READ))(t_DATA_READ_LENGTH);

end arch;