# Generates a Win32 VERSIONINFO .rc file from data/versions.tsv for a given key (e.g. kernel32.dll.rc or x86/kernel32.dll.rc).
file(STRINGS "${TSV}" rows)
set(found FALSE)
foreach(row IN LISTS rows)
    string(REPLACE "\t" ";" cols "${row}")
    list(GET cols 0 k)
    if(k STREQUAL "${KEY}")
        list(GET cols 1 fv)
        list(GET cols 2 pv)
        list(GET cols 3 ft)
        list(GET cols 4 desc)
        list(GET cols 5 fvs)
        list(GET cols 6 iname)
        list(GET cols 7 oname)
        list(GET cols 8 pname)
        list(GET cols 9 pvs)
        list(GET cols 10 cname)
        list(GET cols 11 copyr)
        set(found TRUE)
        break()
    endif()
endforeach()
if(NOT found)
    # Fallback default Windows 11 26300 version info if not listed
    set(fv "10,0,26300,9457")
    set(pv "10,0,26300,9457")
    set(ft "0x2L")
    get_filename_component(oname "${KEY}" NAME_WE)
    set(desc "${oname}")
    set(fvs "10.0.26300.9457")
    set(iname "${oname}")
    set(pname "Microsoft Windows Operating System")
    set(pvs "10.0.26300.9457")
    set(cname "Microsoft Corporation")
    set(copyr "\\251 Microsoft Corporation. All rights reserved.")
endif()
file(WRITE "${OUTPUT}" "1 VERSIONINFO
FILEVERSION ${fv}
PRODUCTVERSION ${pv}
FILEFLAGSMASK 0x3fL
FILEFLAGS 0x0L
FILEOS 0x40004L
FILETYPE ${ft}
FILESUBTYPE 0x0L
BEGIN
    BLOCK \"StringFileInfo\"
    BEGIN
        BLOCK \"040904B0\"
        BEGIN
            VALUE \"CompanyName\", \"${cname}\"
            VALUE \"FileDescription\", \"${desc}\"
            VALUE \"FileVersion\", \"${fvs}\"
            VALUE \"InternalName\", \"${iname}\"
            VALUE \"LegalCopyright\", \"${copyr}\"
            VALUE \"OriginalFilename\", \"${oname}\"
            VALUE \"ProductName\", \"${pname}\"
            VALUE \"ProductVersion\", \"${pvs}\"
        END
    END
    BLOCK \"VarFileInfo\"
    BEGIN
        VALUE \"Translation\", 0x0409, 1200
    END
END
")
