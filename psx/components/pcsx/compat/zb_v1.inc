/* PAPP port: Zba / Zbb instructions of the UNAI assembly (unai_poly_rows.S,
   unai_poly_gt.S, unai_poly_esp_pie.S) as RV32I sequences, for the copy built
   for v1.x chips (no Zba / Zbb / Zbs there: illegal instruction). build.py
   puts this file in front of those files with -include; the v3.x copy runs
   the instructions themselves. GAS looks up macros before instructions.

   No scratch register: each form handles rd equal to a source. Labels are
   .Lzb\@ (unique per expansion), so the code's own 1f / 2b labels keep
   their targets. rori / ror / bseti are patched at their three uses. */

.macro sh1add rd, rs1, rs2
.ifc \rd,\rs2
.ifc \rd,\rs1
	.error "zb_v1: sh1add with rd = rs1 = rs2"
.else
	add	\rd, \rd, \rs1
	add	\rd, \rd, \rs1
.endif
.else
	slli	\rd, \rs1, 1
	add	\rd, \rd, \rs2
.endif
.endm

.macro sh2add rd, rs1, rs2
.ifc \rd,\rs2
.ifc \rd,\rs1
	.error "zb_v1: sh2add with rd = rs1 = rs2"
.else
	add	\rd, \rd, \rs1
	add	\rd, \rd, \rs1
	add	\rd, \rd, \rs1
	add	\rd, \rd, \rs1
.endif
.else
	slli	\rd, \rs1, 2
	add	\rd, \rd, \rs2
.endif
.endm

/* rd = rs1 when "keep rs1, rs2" branches, else rs2; skip is its inverse */
.macro zb_pick keep, skip, rd, rs1, rs2
.ifc \rd,\rs1
	\keep	\rs1, \rs2, .Lzb\@
	mv	\rd, \rs2
.else
.ifc \rd,\rs2
	\skip	\rs1, \rs2, .Lzb\@
	mv	\rd, \rs1
.else
	mv	\rd, \rs1
	\keep	\rs1, \rs2, .Lzb\@
	mv	\rd, \rs2
.endif
.endif
.Lzb\@:
.endm

.macro min rd, rs1, rs2
	zb_pick	blt, bge, \rd, \rs1, \rs2
.endm
.macro max rd, rs1, rs2
	zb_pick	bge, blt, \rd, \rs1, \rs2
.endm
.macro minu rd, rs1, rs2
	zb_pick	bltu, bgeu, \rd, \rs1, \rs2
.endm
.macro maxu rd, rs1, rs2
	zb_pick	bgeu, bltu, \rd, \rs1, \rs2
.endm
