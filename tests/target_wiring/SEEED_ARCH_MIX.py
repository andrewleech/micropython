# SPI0: connect J4_14 (MOSI, LPSPI3 SDO) to J4_13 (MISO, LPSPI3 SDI).
# I2C: connect J3_16 to J4_07 (SCL), and J3_17 to J4_06 (SDA).
i2c_nonblocking_controller_args = (0,)
i2c_nonblocking_controller_kwargs = {}
i2c_nonblocking_target_args = (1,)
i2c_nonblocking_target_kwargs = {}
i2c_nonblocking_pins = ("J3_16", "J3_17")
spi_standalone_args_list = [(0,)]
spi_loopback_args = (0,)
spi_loopback_kwargs = {}
