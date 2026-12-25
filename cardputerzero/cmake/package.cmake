# SPDX-License-Identifier: MIT
#
# defeatist-music-player_<version>_arm64.deb, with CPack. The package is
# made by .github/workflows/cardputerzero.yml, from a tag.
#
# FFmpeg's libraries are in Depends and not in the package: Debian's build
# of them is GPL (ARCHITECTURE.md, 9012). cmake/check-deb.sh looks.

set(_doc share/doc/defeatist-music-player)
configure_file("${CMAKE_CURRENT_LIST_DIR}/defeatist.desktop.in" "${CMAKE_CURRENT_BINARY_DIR}/defeatist.desktop" @ONLY)
# The store takes a program in /usr/bin only if its name starts with the
# package's. cmake/check-deb.sh looks.
set_target_properties(defeatist PROPERTIES OUTPUT_NAME defeatist-music-player)
set_target_properties(defeatist_play PROPERTIES OUTPUT_NAME defeatist-music-player-play)
install(TARGETS defeatist defeatist_play RUNTIME DESTINATION bin)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/defeatist.desktop" DESTINATION share/APPLaunch/applications)
install(FILES assets/defeatist.png DESTINATION share/APPLaunch/share/images)
# What is built in, and its licences. minimp3 is CC0 and says so itself.
install(FILES ../LICENSE DESTINATION ${_doc})
install(FILES LICENSE.template DESTINATION ${_doc} RENAME LICENSE.cardputerzero-template)
install(FILES "${TAB5}/components/wavpack/COPYING" DESTINATION ${_doc} RENAME LICENSE.wavpack)
install(FILES "${TAB5}/main/fmbank.LICENSE" DESTINATION ${_doc} RENAME LICENSE.dmxopl)
install(FILES "${lvgl_SOURCE_DIR}/LICENCE.txt" DESTINATION ${_doc} RENAME LICENSE.lvgl)
install(FILES "${miniaudio_SOURCE_DIR}/LICENSE" DESTINATION ${_doc} RENAME LICENSE.miniaudio)
install(FILES "${cjson_SOURCE_DIR}/LICENSE" DESTINATION ${_doc} RENAME LICENSE.cjson)

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME defeatist-music-player)
# 0.9.0~pre1 is before 0.9.0 to apt, and 0.9.0-pre1 is after it. The file's
# name has the -, as GitHub would change a ~ there.
string(REPLACE "-" "~" CPACK_PACKAGE_VERSION "${DEFEATIST_VERSION}")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_STRIP_FILES ON)
set(CPACK_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS
    OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
set(CPACK_DEBIAN_FILE_NAME "defeatist-music-player_${DEFEATIST_VERSION}_arm64.deb")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE arm64)
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Sudrien <_+github@sudrien.net>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Music player for the CardputerZero")
set(CPACK_DEBIAN_PACKAGE_SECTION sound)
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/Sudrien/defeatist-music-player")
# Written out, since the build machine is not a Debian 13 to ask. libasound
# is opened at run time. Noto has Chinese and Japanese, and so has
# AlibabaPuHuiTi, which no Debian package has: the launcher's, applaunch,
# does. DejaVu has what they have not: Persian, Arabic, Hebrew.
string(JOIN ", " CPACK_DEBIAN_PACKAGE_DEPENDS
    libc6 libstdc++6 libgcc-s1
    "libavcodec61 | libavcodec-extra61" libavutil59
    libavformat61 libswscale8
    "libcurl4t64 | libcurl4" ca-certificates "libssl3t64 | libssl3" libsystemd0
    "libasound2t64 | libasound2" libfreetype6 "libpng16-16t64 | libpng16-16" zlib1g
    fonts-dejavu-core fonts-noto-cjk applaunch)
# For a realtime thread. Without it there is sound, and it can skip.
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS rtkit)
include(CPack)
