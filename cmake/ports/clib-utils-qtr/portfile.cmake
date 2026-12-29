# header-only library
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO QTR-Modding/CLibUtilsQTR
    REF v2.5.1
    SHA512 92cd3809443a0cd27a2b94728bc25a1674ac8a50f0e8d8b10b2865425250d6d8cadf260545993b1022da6711197748d3b72c76ced3c1521334f1921c38f475e0
    HEAD_REF main
)

# Install codes
set(CLibUtilsQTR_SOURCE	${SOURCE_PATH}/include/CLibUtilsQTR)
file(INSTALL ${CLibUtilsQTR_SOURCE} DESTINATION ${CURRENT_PACKAGES_DIR}/include)

# CommonLibSSE-NG 16 moved SkyrimVM::impl behind GetVMRuntimeData() for the 1.7 layout.
vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/include/CLibUtilsQTR/Papyrus.hpp" "skyrimVM->impl" "skyrimVM->GetVMRuntimeData().impl")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
