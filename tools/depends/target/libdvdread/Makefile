include ../../Makefile.include LIBDVDREAD-VERSION ../../download-files.include
DEPS = ../../Makefile.include LIBDVDREAD-VERSION Makefile ../../download-files.include \
                                  01-all-disableopendir.patch \
                                  02-all-disablesymlink.patch \
                                  03-win-add_defines.patch \
                                  04-win-uwp_compat.patch \
                                  05-win-remove_stat.patch \
                                  06-win-remove_config_h.patch \
                                  07-emscripten-bswap.patch \
                                  08-win-ssize_t.patch \
                                  09-all-disableprobe.patch \
                                  10-all-dvd_reader-check-args-before-deref.patch \
                                  11-all-nav_read-zero-init-pci.patch \
                                  12-all-dvd_udf-document-UDFGetAVDP-returns.patch \
                                  13-all-dvd_udf-UDFGetAVDP-returns-0-or-1.patch \
                                  14-all-dvd_udf-fix-bogus-error-returns.patch \
                                  15-all-dvd_udf-UDFFindFile-0-on-error.patch \
                                  16-all-dvd_udf-DVDReadLBUDF-returns-ssize_t.patch \
                                  17-all-dvd_udf-dont-hide-read-errors-in-UDFGetAVDP.patch \
                                  18-all-ifo_read-PTT-no-unaligned-cast.patch \
                                  19-all-ifo_read-PTT-no-read-past-end.patch \
                                  20-all-dvd_reader-correct-size-path-buffer.patch \
                                  21-all-dvd_reader-bound-directory-path.patch \
                                  22-all-dvd_udf-backup-VDS-from-rvds.patch \
                                  23-all-ifo_read-avoid-large-negative-info_length.patch \
                                  24-all-ifo_read-error-if-vobu_admap-last_byte-too-small.patch \
                                  25-all-dvd_udf-file-set-descriptor-from-the-logical-volume.patch \
                                  26-all-ifo_read-free-a-partly-read-command-table-once.patch \
                                  27-all-dvd_reader-DVDReadBytes-buffer-size-in-size_t.patch

MESON_BUILD_TYPE=release

ifeq ($(DEBUG_BUILD), yes)
  MESON_BUILD_TYPE=debug
endif

# configuration settings
CONFIGURE = $(NATIVEPREFIX)/bin/python3 $(NATIVEPREFIX)/bin/meson setup \
  --prefix=$(PREFIX) \
  --libdir=lib \
  --buildtype=$(MESON_BUILD_TYPE) \
  -Denable_docs=false \
  -Dlibdvdcss=enabled \
  . build

ifeq ($(CROSS_COMPILING), yes)
  CONFIGURE += --cross-file=$(PREFIX)/share/cross-file.meson
  export CC=$(CC_FOR_BUILD)
  export CXX=$(CXX_FOR_BUILD)
  export CFLAGS=$(CFLAGS_FOR_BUILD)
  export CXXFLAGS=$(CXXFLAGS_FOR_BUILD)
else
  export CC CXX CFLAGS CXXFLAGS
endif
export PKG_CONFIG_PATH=$(PREFIX)/lib/pkgconfig

LIBDYLIB=$(PLATFORM)/build/src/$(BYPRODUCT)

all: .installed-$(PLATFORM)

.configured-$(PLATFORM): $(DEPS) | $(TARBALLS_LOCATION)/$(ARCHIVE).$(HASH_TYPE)
	rm -rf $(PLATFORM); mkdir -p $(PLATFORM)
	cd $(PLATFORM); $(ARCHIVE_TOOL) $(ARCHIVE_TOOL_FLAGS) $(TARBALLS_LOCATION)/$(ARCHIVE)
	cd $(PLATFORM); patch -p1 -i ../01-all-disableopendir.patch
	cd $(PLATFORM); patch -p1 -i ../02-all-disablesymlink.patch
	cd $(PLATFORM); patch -p1 -i ../09-all-disableprobe.patch
	cd $(PLATFORM); patch -p1 -i ../10-all-dvd_reader-check-args-before-deref.patch
	cd $(PLATFORM); patch -p1 -i ../11-all-nav_read-zero-init-pci.patch
	cd $(PLATFORM); patch -p1 -i ../12-all-dvd_udf-document-UDFGetAVDP-returns.patch
	cd $(PLATFORM); patch -p1 -i ../13-all-dvd_udf-UDFGetAVDP-returns-0-or-1.patch
	cd $(PLATFORM); patch -p1 -i ../14-all-dvd_udf-fix-bogus-error-returns.patch
	cd $(PLATFORM); patch -p1 -i ../15-all-dvd_udf-UDFFindFile-0-on-error.patch
	cd $(PLATFORM); patch -p1 -i ../16-all-dvd_udf-DVDReadLBUDF-returns-ssize_t.patch
	cd $(PLATFORM); patch -p1 -i ../17-all-dvd_udf-dont-hide-read-errors-in-UDFGetAVDP.patch
	cd $(PLATFORM); patch -p1 -i ../18-all-ifo_read-PTT-no-unaligned-cast.patch
	cd $(PLATFORM); patch -p1 -i ../19-all-ifo_read-PTT-no-read-past-end.patch
	cd $(PLATFORM); patch -p1 -i ../20-all-dvd_reader-correct-size-path-buffer.patch
	cd $(PLATFORM); patch -p1 -i ../21-all-dvd_reader-bound-directory-path.patch
	cd $(PLATFORM); patch -p1 -i ../22-all-dvd_udf-backup-VDS-from-rvds.patch
	cd $(PLATFORM); patch -p1 -i ../23-all-ifo_read-avoid-large-negative-info_length.patch
	cd $(PLATFORM); patch -p1 -i ../24-all-ifo_read-error-if-vobu_admap-last_byte-too-small.patch
	cd $(PLATFORM); patch -p1 -i ../25-all-dvd_udf-file-set-descriptor-from-the-logical-volume.patch
ifeq ($(TARGET_PLATFORM),windows)
	cd $(PLATFORM); patch -p1 -i ../03-win-add_defines.patch
	cd $(PLATFORM); patch -p1 -i ../04-win-uwp_compat.patch
	cd $(PLATFORM); patch -p1 -i ../05-win-remove_stat.patch
	cd $(PLATFORM); patch -p1 -i ../06-win-remove_config_h.patch
	cd $(PLATFORM); patch -p1 -i ../08-win-ssize_t.patch
endif
ifeq ($(OS),wasm)
	cd $(PLATFORM); patch -p1 -i ../07-emscripten-bswap.patch
endif
	cd $(PLATFORM); $(CONFIGURE)
	touch $@

$(LIBDYLIB): .configured-$(PLATFORM)
	cd $(PLATFORM)/build; $(NATIVEPREFIX)/bin/ninja -v

.installed-$(PLATFORM): $(LIBDYLIB)
	cd $(PLATFORM)/build; $(NATIVEPREFIX)/bin/ninja -v install
	touch $@

clean:
	$(MAKE) -C $(PLATFORM) clean
	rm -f .installed-$(PLATFORM) .configured-$(PLATFORM)

distclean::
	rm -rf $(PLATFORM) .installed-$(PLATFORM) .configured-$(PLATFORM)
