# IPRO6M EVK Bench - Top Level Kconfig
#
# Note: Requires srctree to be set to SDK root (handled by Makefile)

mainmenu "IPRO6M EVK Bench Configuration"

# Include SDK-wide configuration (paths relative to srctree = SDK root)
source "bsp/Kconfig"
source "components/Kconfig"

# Application-specific configuration (relative to srctree)
source "apps/platform/ipro6m_evk_bench/Kconfig"
