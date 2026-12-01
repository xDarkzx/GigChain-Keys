# vcpkg's own rtaudio port with one more patch: fix-mmcss-handle-leak.patch.
# RtAudio's WASAPI thread registers itself with MMCSS ("Pro Audio") on every
# stream start and never gives the handle back, so each start (the app's,
# a panic, a new buffer size, a device coming back) leaked a kernel handle
# (found by the soak, tests\soak). Unfixed upstream (6.0.1 and master).
# And fix-pulse-leaks.patch: PulseAudio's device listing never gave back its
# three requests, and closing a stream never freed its conversion buffer
# (found by LeakSanitizer, the linux-asan build).
# And fix-jack-buffer-size-change.patch (#106): a JACK stream took the server's
# block size once, at open, and refused every cycle of another size; PipeWire's
# graph changes size as clients come and go (and its JACK reports a size at
# open that the graph may not run at), so the sound stopped, and opening the
# stream again met the same mismatch, every second. The stream now follows the
# server's size (up to 8192 frames), saying so once, with both sizes.
# And add-jack-set-buffer-size.patch (#109): RtAudio::setServerBufferSize asks
# the JACK server for another block size through the stream's own client
# (jack_set_buffer_size; with PipeWire's JACK a client's request is its own,
# so it must be the stream's), and the open stream follows it, so a new
# buffer size applies while the app runs. Other APIs say it is not theirs.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO thestk/rtaudio
    REF ${VERSION}
    SHA512 085feb2673185460717ba45fc87254961e477823759e11281092c1ba13301303de1cd36aa9efeba0710cbf2c70f2e2f7f9e41173cf372ded528c41612b19acd5
    HEAD_REF master
    PATCHES
        fix-pulse.patch
        fix-mmcss-handle-leak.patch
        fix-pulse-leaks.patch
        fix-jack-buffer-size-change.patch
        add-jack-set-buffer-size.patch
)

string(COMPARE EQUAL "${VCPKG_CRT_LINKAGE}" "static" RTAUDIO_STATIC_MSVCRT)

# Linux sound systems come from the system (their -dev packages), as Linux
# apps use them: shared libraries matching the running sound server and the
# system's own device configuration (tools/setup-linux.sh installs them).
vcpkg_check_features(OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        asio  RTAUDIO_API_ASIO
        alsa  RTAUDIO_API_ALSA
        jack  RTAUDIO_API_JACK
        pulse RTAUDIO_API_PULSE
)
set(PKG_OPT "")
if("pulse" IN_LIST FEATURES OR "jack" IN_LIST FEATURES)
    vcpkg_find_acquire_program(PKGCONFIG)
    set(PKG_OPT "-DPKG_CONFIG_EXECUTABLE=${PKGCONFIG}")
endif()
vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DRTAUDIO_STATIC_MSVCRT=${RTAUDIO_STATIC_MSVCRT}
        ${FEATURE_OPTIONS}
        ${PKG_OPT}
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup()
vcpkg_fixup_pkgconfig()
vcpkg_copy_pdbs()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
