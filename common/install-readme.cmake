# 安装目录将双端文档放在同一级。对只随源码分发的文件保留路径说明，
# 不在离线 SDK 中创建指向源码树或开发者本机的链接。
function(rapidlink_install_readme name)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" doc)
    string(REPLACE "](../envelope/README.md)" "](README-envelope.md)" doc "${doc}")
    string(REPLACE "](typescript/README.md#" "](README-client-typescript.md#" doc "${doc}")
    string(REGEX REPLACE "\\[([^]\n]+)\\]\\(((\\.\\./|tests/|src/)[^#)\n]+)(#[^)\n]*)?\\)"
           "\\1（源码 `\\2`）" doc "${doc}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sdk/${name}" CONTENT "${doc}" @ONLY)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/sdk/${name}" DESTINATION .)
endfunction()
