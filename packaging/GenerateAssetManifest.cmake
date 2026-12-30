cmake_policy(SET CMP0009 NEW) # standalone cmake -P does not inherit project policies

if(NOT IS_DIRECTORY "${ASSETS_DIR}/Data")
    message(FATAL_ERROR "ASSETS_DIR must contain the staged Data directory")
endif()

# Check each directory before expanding its names as CMake lists. A semicolon in
# a filename otherwise becomes a list separator before it can be validated.
function(validate_asset_names directory)
    if(IS_SYMLINK "${directory}")
        message(FATAL_ERROR "Asset directories cannot be symlinks")
    endif()
    file(GLOB unsupported "${directory}/*[;\r\n]*")
    if(NOT "${unsupported}" STREQUAL "")
        message(FATAL_ERROR "Asset paths cannot contain semicolons or line breaks")
    endif()
    file(GLOB children "${directory}/*")
    foreach(child IN LISTS children)
        if(IS_DIRECTORY "${child}")
            validate_asset_names("${child}")
        endif()
    endforeach()
endfunction()
if(ASSETS_DIR MATCHES ";")
    message(FATAL_ERROR "ASSETS_DIR cannot contain semicolons")
endif()
validate_asset_names("${ASSETS_DIR}/Data")

# Android's packager leaves out the assets that its default ignoreAssetsPattern names,
# "!.svn:!.git:!.ds_store:!*.scc:.*:<dir>_*:!CVS:!thumbs.db:!picasa.ini:!*~", matching each
# path component without regard to case (aapt2's FileFilter). The build doesn't override the
# pattern. A manifest that listed such a file would make every launch fail, because extraction
# can't read a file that isn't in the APK. Names with semicolons were rejected above, so the
# path splits safely into a list.
function(android_ignores_asset asset result)
    string(TOLOWER "${asset}" lowered)
    string(REPLACE "/" ";" components "${lowered}")
    list(LENGTH components count)
    math(EXPR last "${count} - 1")
    set(ignored FALSE)
    set(index 0)
    foreach(name IN LISTS components)
        if(name MATCHES "^\\." OR name MATCHES "\\.scc$" OR name MATCHES "~$"
                OR name STREQUAL "cvs" OR name STREQUAL "thumbs.db" OR name STREQUAL "picasa.ini"
                OR (index LESS last AND name MATCHES "^_"))
            set(ignored TRUE)
        endif()
        math(EXPR index "${index} + 1")
    endforeach()
    set(${result} ${ignored} PARENT_SCOPE)
endfunction()

file(GLOB_RECURSE asset_files LIST_DIRECTORIES false RELATIVE "${ASSETS_DIR}" "${ASSETS_DIR}/Data/*")
list(SORT asset_files)
set(manifest "")
set(content_manifest "")
foreach(asset IN LISTS asset_files)
    if(asset STREQUAL "Data/files.txt" OR asset STREQUAL "Data/content.sha256")
        continue()
    endif()
    android_ignores_asset("${asset}" ignored)
    if(ignored)
        continue()
    endif()
    if(asset MATCHES "[\r\n]")
        message(FATAL_ERROR "Asset paths cannot contain line breaks")
    endif()
    file(SHA256 "${ASSETS_DIR}/${asset}" digest)
    string(APPEND manifest "${asset}\n")
    string(APPEND content_manifest "${digest}  ${asset}\n")
endforeach()
string(SHA256 content_id "${content_manifest}")
file(WRITE "${ASSETS_DIR}/Data/files.txt" "${manifest}")
file(WRITE "${ASSETS_DIR}/Data/content.sha256" "${content_id}")
