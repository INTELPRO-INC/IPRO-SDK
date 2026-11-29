/*
 * Copyright (c) 2026 INTELPRO
 * SPDX-License-Identifier: Apache-2.0
 *
 * The rv32imafc_zba_zbb_zbc_zbs libgcc multilib carries an (empty) Zcmt
 * table-jump section in a few objects. Give it a home in flash so the
 * linker's orphan-section warning cannot trip a --fatal-warnings build.
 */
SECTION_PROLOGUE(.riscv.jvt,,)
{
	KEEP(*(.riscv.jvt))
} GROUP_LINK_IN(ROMABLE_REGION)

/*
 * bsp/drivers/ipro6_soc/startup/boot2_param.c puts a pointer to
 * Boot2_Param_Save() here for the FreeRTOS startup, which calls the entries
 * between __boot2_param_save_start and _end before .data/.bss init
 * (bsp/board/linker/ipro6/ipro6_common.ld.in). The Zephyr startup does not
 * call it, so the boot2 parameter getters fall back to reading the flash.
 * No KEEP: as in the FreeRTOS script, --gc-sections drops the entry unless
 * a getter is linked. Placed here so the orphan-section warning cannot trip
 * a --fatal-warnings build (twister, drivers.ipro.flash on ipro6s_evb).
 */
SECTION_PROLOGUE(.boot2_param_save,,)
{
	__boot2_param_save_start = .;
	*(.boot2_param_save)
	__boot2_param_save_end = .;
} GROUP_LINK_IN(ROMABLE_REGION)
