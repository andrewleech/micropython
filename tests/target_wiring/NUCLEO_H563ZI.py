# Connect:
# - D0 to D1 (PWM)
# - D11 (PB5, CN7 pin 14) to D12 (PG9, CN7 pin 12) (SPI MOSI to MISO)

can_args = (1,)
can_kwargs = {}

pwm_loopback_pins = [("D0", "D1")]

spi_loopback_args = (1,)
spi_loopback_kwargs = {}
