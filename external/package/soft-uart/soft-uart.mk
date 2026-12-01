################################################################################
#
# soft-uart
#
################################################################################

# The module's source is in this project (kernel/soft_uart).
SOFT_UART_VERSION = local
SOFT_UART_SITE = $(BR2_EXTERNAL_DTRX_PATH)/../kernel/soft_uart
SOFT_UART_SITE_METHOD = local
SOFT_UART_LICENSE = GPL-2.0
SOFT_UART_OVERRIDE_SRCDIR_RSYNC_EXCLUSIONS = --exclude /test

$(eval $(kernel-module))
$(eval $(generic-package))
