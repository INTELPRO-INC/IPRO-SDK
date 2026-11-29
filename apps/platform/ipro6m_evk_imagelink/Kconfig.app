# IPRO6M EVK Image Link - Top Level Kconfig
#
# Note: Requires srctree to be set to SDK root (handled by Makefile)

mainmenu "IPRO6M EVK Image Link Configuration"

# Include SDK-wide configuration (paths relative to srctree = SDK root)
source "bsp/Kconfig"
source "components/Kconfig"

# Application-specific configuration (relative to srctree)
source "apps/platform/ipro6m_evk_imagelink/Kconfig"
