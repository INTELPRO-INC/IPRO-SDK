# IPRO Reef voice control Application - Top Level Kconfig
#
# Note: Requires srctree to be set to SDK root (handled by Makefile)

mainmenu "IPRO Reef voice control Configuration"

# Include SDK-wide configuration
source "bsp/Kconfig"
source "components/Kconfig"

# Application-specific configuration
source "apps/ai/ipro_reef_voice_control/Kconfig"
