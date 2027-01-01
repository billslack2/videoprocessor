FilmFI for VideoProcessor
=========================

The x64 player includes the FilmFI V5 provider, both IFRNet-L models and a
private TensorRT for RTX runtime. Use VP Renderer on a compatible NVIDIA RTX
GPU with a current driver. The development test machine uses an RTX 3080.
Other cards need separate testing. No system Python, CUDA Toolkit or filter
registration is needed. Leave this folder next to VideoProcessor.exe.

Getting started
---------------

1. For a fresh portable copy, extract the entire ZIP to a writable folder.
   Copy VideoProcessor.cfg.example to VideoProcessor.cfg there. Keep your own
   configuration if upgrading. Tester builds are best tried in a new folder.
2. Open Config, then VP Renderer > Motion. Select the profile you use for
   playback and enable FilmFI. Apply. Select Presets for a starting point
   or Advanced to adjust cadence, analysis and sampling directly.
3. For movies, send the original film rate over HDMI. Try Film with Auto
   refresh at 60% strength. 23.976 fps input to 59.94 Hz is one example.
   Film cannot recover a 24 fps movie embedded in a 60 fps signal.
4. For a 59.94 or 60 fps source, use Native 60 with matching output.
   Match 59.94 to 59.94 and 60 to 60. Fixed 60 Hz can cause periodic
   repeated refreshes with 59.94 fps input. Check the actual input and
   output rates in VP. Enable Reconstruction under Subtitles when testing
   real captions.

The first use of an analysis width can take longer while the background
worker prepares engines for your GPU. VP can show original pictures during
preparation and at scene cuts. Leave the generated engines folder on this
computer. Do not copy it or the renderer cache to a different PC.

For feedback, record your GPU and driver, input and display rates, profile,
the setting you changed and the local time of any hitch or caption problem.
Check the live banner and look for a rising generated count in logs\vp.log.
Please review logs for personal information before sharing them.

Components
----------

FilmFI 0.9.6 by FoLLgoTT and IFRNet-L retain their own MIT notices.
See LICENSE.txt, licenses and python for the included third-party notices.
The embedded NVIDIA TensorRT for RTX 1.8 runtime is for use inside this
application on NVIDIA GPUs. Its separate terms are available at
https://docs.nvidia.com/deeplearning/tensorrt-rtx/latest/reference/sla.html
CUDA terms are in licenses\CUDA.txt. The private Python components are
for the player only. Keep the components together with their notices.
