# What `cmake --install` and CPack put into a package. The Windows zip is made by
# scripts/package_release.py from the build tree.

if(WIN32)
  return()
endif()

if(APPLE)
  install(TARGETS nexus BUNDLE DESTINATION .)
  # The bundle is built as nexus.app and shipped as Nexus.app. Two renames, because on a
  # drive that ignores case both names are the same folder.
  install(CODE [[
    set(root "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}")
    file(REMOVE_RECURSE "${root}/nexus.app.part")
    file(RENAME "${root}/nexus.app" "${root}/nexus.app.part")
    file(REMOVE_RECURSE "${root}/Nexus.app")
    file(RENAME "${root}/nexus.app.part" "${root}/Nexus.app")
  ]])
  install(DIRECTORY "${PROJECT_SOURCE_DIR}/assets/floor" "${PROJECT_SOURCE_DIR}/assets/themes"
    DESTINATION Nexus.app/Contents/Resources/assets)
  return()
endif()

install(TARGETS nexus RUNTIME DESTINATION bin)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/assets/floor" "${PROJECT_SOURCE_DIR}/assets/themes"
  DESTINATION share/nexus/assets)
install(FILES "${PROJECT_SOURCE_DIR}/packaging/README-linux.txt"
  DESTINATION share/doc/nexus RENAME README.txt)
# Arch and Fedora look for the licence in share/licenses, Debian in share/doc.
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE"
  "${PROJECT_SOURCE_DIR}/THIRD-PARTY-LICENSES.txt" DESTINATION share/licenses/nexus)
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION share/doc/nexus RENAME copyright)
install(FILES "${PROJECT_SOURCE_DIR}/packaging/linux/nexus.desktop"
  DESTINATION share/applications)
install(FILES "${PROJECT_SOURCE_DIR}/src/app/nexus.png"
  DESTINATION share/icons/hicolor/256x256/apps)

set(CPACK_PACKAGE_NAME nexus)
set(CPACK_PACKAGE_VENDOR "The Nexus project")
set(CPACK_PACKAGE_CONTACT "https://github.com/Iurikon/nexus")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/Iurikon/nexus")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Native desktop command centre for AI coding agents")
set(CPACK_PACKAGE_VERSION "${NEXUS_VERSION}")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_GENERATOR DEB)

# GLFW loads the X11 libraries at run time and the fonts are files of the system, so the
# tools that look at linked libraries find neither.
set(CPACK_DEBIAN_FILE_NAME "nexus_${NEXUS_VERSION}-1_amd64.deb")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE amd64)
set(CPACK_DEBIAN_PACKAGE_RELEASE 1)
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "The Nexus project")
set(CPACK_DEBIAN_PACKAGE_SECTION devel)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS
  "libgl1, libxcursor1, libxext6, libxi6, libxinerama1, libxrandr2, fonts-dejavu-core, fonts-dejavu-mono")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "git, zenity | kdialog, xclip, wl-clipboard, xdg-utils")

set(CPACK_RPM_FILE_NAME "nexus-${NEXUS_VERSION}-1.fc44.x86_64.rpm")
set(CPACK_RPM_PACKAGE_ARCHITECTURE x86_64)
set(CPACK_RPM_PACKAGE_LICENSE MIT)
set(CPACK_RPM_PACKAGE_RELEASE 1)
set(CPACK_RPM_PACKAGE_RELEASE_DIST ON)
set(CPACK_RPM_PACKAGE_REQUIRES
  "libglvnd-glx, libXcursor, libXext, libXi, libXinerama, libXrandr, dejavu-sans-fonts, dejavu-sans-mono-fonts")
set(CPACK_RPM_PACKAGE_RECOMMENDS "git, zenity, xclip, wl-clipboard, xdg-utils")
# These folders belong to other packages.
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
  /usr/share/applications /usr/share/icons /usr/share/icons/hicolor
  /usr/share/icons/hicolor/256x256 /usr/share/icons/hicolor/256x256/apps /usr/share/doc
  /usr/share/licenses)

include(CPack)
