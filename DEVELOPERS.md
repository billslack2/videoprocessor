
# For developers

Get the source from https://github.com/billslack2/videoprocessor

 * MSVC v143 14.44.35207 with matching MFC/ATL and PowerShell 7
    * Follow the [FilmFI build instructions](tools/filmfi/README.md#building-and-checking) for x64 players.
    * Debug builds require the [Visual Leak Detector](https://kinddragon.github.io/vld/) Visual C++ plugin

**Debugging**

 * Directshow call debugging
    * Open regedit
    * Go to Computer\HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\DirectShow\Debug
    * Make key (=folder) VideoProcessor.exe
    * Set folder rights to user who will run it (or all)
    * Close regedit
    * Start application
    * Open regedit
    * Computer\HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\DirectShow\Debug\VideoProcessor.exe\ should have a bunch of entries like TRACE and LogToFile
    * Set log types to 5 or up

## Release packaging

Use `tools/build_installer.ps1 -PortableZip` as documented in the
[installer and portable build guide](docs/VP-0192_INSTALLER.md). Preserve
the hashed toolset records for every source-built binary, including FilmFI.
The full package includes the private runtime and models. The legacy
[staging workflow](docs/VP-0107_RELEASE_LAYOUT.md) validates the build
inputs. Do not distribute a direct copy of your build directory.
