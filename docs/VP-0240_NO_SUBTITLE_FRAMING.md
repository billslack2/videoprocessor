# Subtitles have no movie framing authority

Hard user requirement: never resize or recrop the movie to fit subtitles.
The accepted native detector and explicit user display/fixed-crop/NLS settings
own movie framing. The native detector retains its existing 5% admission.

Classic may make a valid same-size shift. Reconstruction may compose subtitles
within the approved picture. Neither can change source crop dimensions, disable
configured fill, shrink/zoom the movie, install an outward envelope, or replace
the final movie geometry with a post-fill caption hold. A current/confirmed
caption or UI-shaped fallback is not an exception.

When a subtitle cannot be placed, preserve current-source movie framing and
progression and log that limitation. This build does not claim every unusual
caption can always be kept fully visible without a separate subtitle overlay.
It must not conceal layout failure by resizing or holding the movie.

Comparison baseline: 98c4955f081f3f820dc77e34ccd60967c400a230 (previous AR trial).
Viewer-accepted pre-fix rollback: fc9d2ab669e9a15f28b94092dff4a68883c308c2.
Automatic captures, source/output identity logs and existing critical-path timing
remain enabled. Native frame capture is bounded and best effort; its allowance
can exhaust, trigger input may be missing, and slow writes can retain two source
buffers. Config and compatible compiled shader caches are packaged separately
from the active installation. Live playback and GPU/scanout remain to verify.
