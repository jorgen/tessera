# Puts the page beside its programs, with a version made of what they are:
#   cmake -DSITE=<folder> -DSOURCE=<this folder> [-DHEIGHTS=<address>] -P site.cmake
set(all "")
foreach(name tessera.js tessera.wasm tessera_worker.js tessera_worker.wasm)
    file(SHA256 "${SITE}/${name}" hash)
    string(APPEND all "${hash}")
endforeach()
string(SHA256 all "${all}")
string(SUBSTRING "${all}" 0 12 VERSION)
configure_file("${SOURCE}/index.html" "${SITE}/index.html" @ONLY)
configure_file("${SOURCE}/credits.html" "${SITE}/credits.html" COPYONLY)
configure_file("${SOURCE}/favicon.svg" "${SITE}/favicon.svg" COPYONLY)
configure_file("${SOURCE}/fonts-license.txt" "${SITE}/fonts-license.txt" COPYONLY)
