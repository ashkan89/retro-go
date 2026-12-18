function(rg_snes_prepare_tile_impl input_var)
    set(source "${${input_var}}")
    set(cache_start "\t\talwaysinline void GetCachedTile()")
    set(cache_end "\t\talwaysinline void SelectPalette() const")
    string(FIND "${source}" "${cache_start}" first)
    string(FIND "${source}" "${cache_end}" last)
    if(first EQUAL -1 OR last LESS first)
        message(FATAL_ERROR "The Snes9x tile-cache lookup no longer matches upstream")
    endif()
    math(EXPR span "${last} - ${first}")
    string(SUBSTRING "${source}" ${first} ${span} old_cache)
    string(REPLACE "${old_cache}" [=[
		alwaysinline bool GetCachedTile()
		{
			uint32 address = BG.TileAddress + ((Tile & 0x3ff) << BG.TileShift);
			if (Tile & 0x100)
				address += BG.NameSelect;
			address &= 0xffff;
			const uint32 tile_number = address >> BG.TileShift;
			const bool flip = (Tile & H_FLIP) != 0;
			pCache = (flip ? BG.BufferFlip : BG.Buffer) + (tile_number << 6);
			uint8 &status = (flip ? BG.BufferedFlip : BG.Buffered)[tile_number];
			uint8 cached = status;
			if (!cached)
				status = cached = (flip ? BG.ConvertTileFlip : BG.ConvertTile)(pCache, address, Tile & 0x3ff);
			return cached != BLANK_TILE;
		}

]=] source "${source}")
    string(REPLACE "cache.GetCachedTile();\n\t\t\tif (cache.IsBlankTile())"
        "if (!cache.GetCachedTile())" source "${source}")
    string(REPLACE "\n\t\tuint32 TileNumber;\n\t\tuint32 TileAddr;" "" source "${source}")
    set(draw_tile "\t\t\tif (!(Tile & (V_FLIP | H_FLIP)))\n\t\t\t{\n\t\t\t\tbp = cache.Ptr() + bpstart_t::Get(StartLine);")
    string(FIND "${source}" "${draw_tile}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "The Snes9x full-width tile renderer no longer matches upstream")
    endif()
    set(tile_row [=[
			if constexpr (std::is_same<PIXEL, Normal1x1<Blend_None>>::value)
			{
				if (!((Offset | StartLine) & 3) && Z1)
				{
					const uint32 priority = 0x80808080U | (Z1 - 1) * 0x01010101U;
					const uint32 written_depth = Z2 * 0x01010101U;
					auto draw = [&](auto flip_x) {
						RetroGoSnes::draw_tile_rows<decltype(flip_x)::value>(
							GFX.S + Offset, GFX.DB + Offset, cache.Ptr(), GFX.ScreenColors,
							GFX.PPL, StartLine, LineCount, Tile & V_FLIP, priority, written_depth);
					};
					if (Tile & H_FLIP)
						draw(std::true_type{});
					else
						draw(std::false_type{});
					return;
				}
			}
]=])
    # DrawClippedTile16 starts with the same lines. Insert only in DrawTile16.
    string(SUBSTRING "${source}" 0 ${found} draw_prefix)
    string(SUBSTRING "${source}" ${found} -1 draw_suffix)
    set(source "${draw_prefix}${tile_row}\n${draw_suffix}")
    set(backdrop "\t\t\t\tGFX.ScreenColors = &Settings.ForcedBackdrop;")
    string(FIND "${source}" "${backdrop}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "The Snes9x backdrop renderer no longer matches upstream")
    endif()
    set(fast_backdrop [=[
			if constexpr (std::is_same<PIXEL, Normal1x1<Blend_None>>::value)
			{
				if (Left < Right)
				{
					const uint16 color = GFX.ScreenColors[0];
					for (l = GFX.StartY; l <= GFX.EndY; l++, Offset += GFX.PPL)
						RetroGoSnes::draw_backdrop(GFX.S + Offset + Left, GFX.DB + Offset + Left, Right - Left, color);
				}
				return;
			}
]=])
    string(REPLACE "${backdrop}" "${backdrop}\n\n${fast_backdrop}" source "${source}")
    string(REPLACE "#include \"tile.h\"" "#include \"tile.h\"\n#include \"ppu_fast.h\"" source "${source}")
    set(${input_var} "${source}" PARENT_SCOPE)
endfunction()

function(rg_snes_prepare_tile_source input_var)
    set(source "${${input_var}}")
    foreach(planes IN ITEMS 2 4)
        set(signature "uint8 ConvertTile${planes} (uint8 *pCache, uint32 TileAddr, uint32)")
        string(FIND "${source}" "${signature}" begin)
        if(begin EQUAL -1)
            message(FATAL_ERROR "Snes9x ${planes}-plane converter no longer matches upstream")
        endif()
        string(SUBSTRING "${source}" ${begin} -1 tail)
        string(FIND "${tail}" "\n\t}" end)
        if(end EQUAL -1)
            message(FATAL_ERROR "The end of the Snes9x ${planes}-plane converter is missing")
        endif()
        math(EXPR end "${end} + 3")
        string(SUBSTRING "${tail}" 0 ${end} old_converter)
        string(REPLACE "${old_converter}"
            "${signature}\n\t{\n\t\treturn RetroGoSnes::convert_tile<${planes}>(&Memory.VRAM[TileAddr], reinterpret_cast<uint32_t *>(pCache)) ? TRUE : BLANK_TILE;\n\t}"
            source "${source}")
    endforeach()
    string(FIND "${source}" "#include \"tileimpl.h\"" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "The Snes9x tile implementation include no longer matches upstream")
    endif()
    string(REPLACE "#include \"tileimpl.h\"" "#include \"rg_snes_tileimpl.h\"" source "${source}")
    set(${input_var} "${source}" PARENT_SCOPE)
endfunction()
