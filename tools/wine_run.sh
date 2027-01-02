# wine_run <wine> <frontend.exe> [what it is told...]
#
# What dies under Wine outside of Windows code (in the Vulkan driver, say)
# ends without a word and with 0, as if all had gone well.  So a frontend
# that got to its end writes that to the file HL_ENDED names, and 0 without
# it is 134 here.  (The scripts of tools/d3d9 and tools/d3d11 use this.)
wine_run() {
    ended="$(mktemp)"
    is=0
    HL_ENDED="${ended}" "$@" || is=$?
    if [ "${is}" -eq 0 ] && ! [ -s "${ended}" ]; then
        echo "the frontend died on its way" >&2
        is=134
    fi
    rm -f "${ended}"
    return "${is}"
}
