# Include after n64.mk in any Makefile that links an RSP overlay, and link $(BUILD_DIR)/.../rsp_x.fix.o instead of
# rsp_x.o.
#
# Why: n64.mk turns the overlay's text, data and meta into objects with `objcopy -I binary`, which names their
# symbols after the file's path with every character that is not a letter or digit replaced by '_'. n64.mk then
# renames them to rsp_x_text_start etc., but builds the old name by replacing only '/' and '.': a build folder
# with a '-' in its name makes the rename miss, and the link fails with "undefined reference to rsp_x_text_start". This
# rule does the rename with the full replacement; where n64.mk's rename already worked, the old names are absent and
# objcopy changes nothing.
$(BUILD_DIR)/%.fix.o: $(BUILD_DIR)/%.o
	p=$$(printf '%s' '$(basename $<)' | sed 's/[^A-Za-z0-9]/_/g'); n='$(notdir $(basename $<))'; args=''; \
	for s in text data meta; do for e in start end size; do \
		args="$$args --redefine-sym _binary_$${p}_$${s}_bin_$${e}=$${n}_$${s}_$${e}"; \
	done; done; \
	$(N64_OBJCOPY) $$args $< $@
