# Runs while CPack packages for macOS, once the files of the package are staged and stripped. Stripping a binary breaks
# the signature that the build gave it, and macOS on Apple silicon refuses to run a binary whose signature is broken, so
# sign the staged bundle again, from the inside out.
#
# LADYBIRD_CODESIGN_IDENTITY in the environment names the identity to sign with, such as
# "Developer ID Application: Name (TEAMID)". Without it, the bundle is signed ad hoc: it runs on the machine that
# packaged it, and elsewhere once the quarantine attribute that downloads carry is removed.

if (NOT CPACK_SYSTEM_NAME MATCHES "^macOS")
    return()
endif()

file(GLOB bundles LIST_DIRECTORIES true
    "${CPACK_TEMPORARY_DIRECTORY}/bundle/Ladybird.app"
    "${CPACK_TEMPORARY_DIRECTORY}/*/bundle/Ladybird.app"
    "${CPACK_TEMPORARY_DIRECTORY}/*/*/bundle/Ladybird.app")
if (NOT bundles)
    return()
endif()

set(identity "$ENV{LADYBIRD_CODESIGN_IDENTITY}")
if (identity STREQUAL "")
    set(identity "-")
endif()

# Notarization requires the hardened runtime and a secure timestamp, which only a real identity can get.
set(codesign codesign --force --sign "${identity}" --options runtime)
if (NOT identity STREQUAL "-")
    list(APPEND codesign --timestamp)
endif()

function(sign)
    execute_process(COMMAND ${codesign} ${ARGN} OUTPUT_QUIET ERROR_VARIABLE error RESULT_VARIABLE result)
    if (NOT result EQUAL 0)
        message(FATAL_ERROR "Signing failed: ${ARGN}\n${error}")
    endif()
endfunction()

foreach (bundle IN LISTS bundles)
    cmake_path(GET bundle PARENT_PATH bundle_parent)
    cmake_path(GET bundle_parent PARENT_PATH package_root)
    set(entitlements_dir "${package_root}/entitlements")
    set(contents "${bundle}/Contents")
    message(STATUS "Signing ${bundle} with identity '${identity}'")

    # The release entitlements keep library validation on, which requires every library to carry the team identifier
    # of the executable that loads it. Ad hoc signatures carry none, so turn library validation off for those.
    # Outside the staged files, so that the archive never takes them in.
    set(work_dir "${CPACK_TEMPORARY_DIRECTORY}/../ladybird_signing_entitlements")
    file(MAKE_DIRECTORY "${work_dir}")
    function(entitlements_for name output)
        set(source "${entitlements_dir}/${name}.release.entitlements")
        if (NOT EXISTS "${source}")
            message(FATAL_ERROR "There are no release entitlements for ${name} at ${source}")
        endif()
        set(destination "${work_dir}/${name}.entitlements")
        file(COPY_FILE "${source}" "${destination}")
        if (identity STREQUAL "-")
            # PlistBuddy, unlike plutil, does not read the dots in the key as a path.
            execute_process(COMMAND /usr/libexec/PlistBuddy
                -c "Delete :com.apple.security.cs.disable-library-validation" "${destination}"
                OUTPUT_QUIET ERROR_QUIET)
            execute_process(COMMAND /usr/libexec/PlistBuddy
                -c "Add :com.apple.security.cs.disable-library-validation bool true" "${destination}"
                OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
        endif()
        set(${output} "${destination}" PARENT_SCOPE)
    endfunction()

    # Libraries and plugins first, since the signatures of what loads them seal them.
    file(GLOB_RECURSE libraries LIST_DIRECTORIES false "${contents}/lib/*.dylib" "${contents}/PlugIns/*.dylib")
    foreach (library IN LISTS libraries)
        if (NOT IS_SYMLINK "${library}")
            sign("${library}")
        endif()
    endforeach()

    # Sparkle's programs are signed before the framework that contains them.
    set(sparkle "${contents}/Frameworks/Sparkle.framework")
    if (EXISTS "${sparkle}")
        file(GLOB sparkle_services LIST_DIRECTORIES true "${sparkle}/Versions/B/XPCServices/*.xpc")
        foreach (program IN ITEMS "${sparkle}/Versions/B/Autoupdate" "${sparkle}/Versions/B/Updater.app" ${sparkle_services})
            if (EXISTS "${program}")
                sign("${program}")
            endif()
        endforeach()
        sign("${sparkle}")
    endif()

    # Then every executable besides the bundle's own, with its entitlements.
    execute_process(COMMAND /usr/libexec/PlistBuddy -c "Print :CFBundleExecutable" "${contents}/Info.plist"
        OUTPUT_VARIABLE main_executable OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    file(GLOB executables LIST_DIRECTORIES false "${contents}/MacOS/*")
    foreach (executable IN LISTS executables)
        cmake_path(GET executable FILENAME name)
        if (name STREQUAL main_executable)
            continue()
        endif()
        entitlements_for("${name}" entitlements)
        sign(--entitlements "${entitlements}" "${executable}")
    endforeach()

    # And the bundle last, which seals everything in it.
    entitlements_for("${main_executable}" entitlements)
    sign(--entitlements "${entitlements}" "${bundle}")

    execute_process(COMMAND codesign --verify --deep --strict "${bundle}" ERROR_VARIABLE error RESULT_VARIABLE result)
    if (NOT result EQUAL 0)
        message(FATAL_ERROR "The signed bundle does not verify:\n${error}")
    endif()
    file(REMOVE_RECURSE "${work_dir}")
endforeach()
