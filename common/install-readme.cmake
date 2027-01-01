# 安装目录将双端文档放在同一级。对只随源码分发的文件保留路径说明，
# 不在离线 SDK 中创建指向源码树或开发者本机的链接。
function(rapidlink_install_readme name)
    set(subdir ".")
    if(ARGC GREATER 1)
        set(subdir "${ARGV1}")
    endif()
    string(REGEX REPLACE "\\.md$" "" stem "${name}")
    set(source_en "${CMAKE_CURRENT_SOURCE_DIR}/${subdir}/README.md")
    set(source_zh "${CMAKE_CURRENT_SOURCE_DIR}/${subdir}/README.zh-CN.md")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source_en}" "${source_zh}")

    file(READ "${source_en}" doc_en)
    string(REPLACE "(./README.zh-CN.md)" "(./${stem}.zh-CN.md)" doc_en "${doc_en}")
    string(REPLACE "](../envelope/README.md)" "](README-envelope.md)" doc_en "${doc_en}")
    string(REPLACE "](../envelope/README.md#" "](README-envelope.md#" doc_en "${doc_en}")
    string(REPLACE "](typescript/README.md#" "](README-client-typescript.md#" doc_en "${doc_en}")
    string(REPLACE "](typescript/README.md)" "](README-client-typescript.md)" doc_en "${doc_en}")
    string(REGEX REPLACE "\\[([^]\n]+)\\]\\(((\\.\\./|tests/|src/)[^#)\n]+)(#[^)\n]*)?\\)"
           "\\1 (source `\\2`)" doc_en "${doc_en}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sdk/${stem}.md" CONTENT "${doc_en}" @ONLY)

    file(READ "${source_zh}" doc_zh)
    string(REPLACE "(./README.md)" "(./${stem}.md)" doc_zh "${doc_zh}")
    string(REPLACE "](../envelope/README.zh-CN.md)" "](README-envelope.zh-CN.md)" doc_zh "${doc_zh}")
    string(REPLACE "](../envelope/README.zh-CN.md#" "](README-envelope.zh-CN.md#" doc_zh "${doc_zh}")
    string(REPLACE "](typescript/README.zh-CN.md#" "](README-client-typescript.zh-CN.md#" doc_zh "${doc_zh}")
    string(REPLACE "](typescript/README.zh-CN.md)" "](README-client-typescript.zh-CN.md)" doc_zh "${doc_zh}")
    string(REGEX REPLACE "\\[([^]\n]+)\\]\\(((\\.\\./|tests/|src/)[^#)\n]+)(#[^)\n]*)?\\)"
           "\\1（源码 `\\2`）" doc_zh "${doc_zh}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/sdk/${stem}.zh-CN.md" CONTENT "${doc_zh}" @ONLY)

    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/sdk/${stem}.md"
        "${CMAKE_CURRENT_BINARY_DIR}/sdk/${stem}.zh-CN.md"
        DESTINATION .)
endfunction()
