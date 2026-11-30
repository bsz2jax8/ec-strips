# EuroScope SDK files

`EuroScopePlugIn.h` and `EuroScopePlugInDll.lib` belong to EuroScope, so they are not
in this repository. For a local build, copy both from your EuroScope installation
(`EuroScope\PlugInEnvironment\`) into this folder; git ignores them.

GitHub builds take them from the repository secret `ES_SDK`: base64 of a `.tar.xz`
with the two files, made for example with
`tar -cf - EuroScopePlugIn.h EuroScopePlugInDll.lib | xz -9e | base64 -w0`.
