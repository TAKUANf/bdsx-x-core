{
  "targets": [
    {
      "target_name": "bdsx_core",
      "defines": [
        "NAPI_VERSION=8",
        "WIN32_LEAN_AND_MEAN",
        "NOMINMAX",
        "_CRT_SECURE_NO_WARNINGS"
      ],
      "sources": [
        "src/addon.cpp",
        "src/handle_table.cpp",
        "src/pointers.cpp",
        "src/chakra_bridge.cpp",
        "src/cgate.cpp",
        "src/sehandler.cpp",
        "src/jshook.cpp",
        "src/uvasync.cpp",
        "src/mtqueue.cpp",
        "src/test_helpers.cpp"
      ],
      "include_dirs": [
        "src"
      ],
      "libraries": [
        "dbghelp.lib"
      ],
      "msvs_settings": {
        "VCCLCompilerTool": {
          "ExceptionHandling": 1,
          "WholeProgramOptimization": "false",
          "AdditionalOptions": [
            "/W3",
            "/O2"
          ]
        },
        "VCLinkerTool": {
          "LinkTimeCodeGeneration": 0
        }
      }
    }
  ]
}
