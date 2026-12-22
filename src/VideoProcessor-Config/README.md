# VideoProcessor configuration editor

This is the Qt 6 Widgets configuration editor for VP-0097. General,
DirectShow, Shortcuts, and the ordered Queue, VP Renderer, Viewport, and LLDV
profile surfaces are editable and use the shared safe-save/validation core.
Unknown settings and manual sections are preserved.

## Actions and state

Open **Actions → State → User-defined states** to add a state, define its
values and optional direct shortcuts, and choose a default. For example, a
Cinema filter state can have Off and On values. Its shortcuts update VP's
selection. Equipment commands can run through separate command actions.

Under **Startup selections**, choose **Remember last selection** or **Use group
default** independently for each group. Groups without a preference inherit
the general persistence setting.

### Insert Variable

Open **Insert Variable** with the `${}` arrow inside a condition, command line, or enabled
profile or shader rule. Ctrl+Space opens the same picker from the editor.
Choose a category or search names, descriptions and variable syntax. Click
a variable or press Enter to insert it at the cursor. Esc closes the picker.
Insertion separates adjoining words, preserves existing whitespace and leaves
a space at the end for continued typing. Grouping parentheses, quoted command
arguments and options such as `--ratio=${source_aspect}` stay together.

Select **Compare...** to build a comparison and preview the exact expression.
For short lists, choose a value directly. For example, the **Low** option for
Lamp inserts the configured ID even if you rename its label.

```text
${state.lamp} == "low" && ${screen_config} == "Scope"
```

**VP Renderer → Tone Mapping** accepts user states and other profile selections
as well as source variables. Other profile and shader rules use the source
variable set. Under **Actions**, only variables supported by every selected
event are offered, including startup when enabled. For example, select only
**Video delay measured** for `${video_delay_ms}`. For **Source picture aspect
changed**, compare the current and previous active picture ratios.

```text
${source_aspect} >= 2.30 && ${previous.source_aspect} < 2.30
```

For **Run command**, enter an executable path first. The picker inserts only
variables in the arguments. It never runs the command.

Choose **Activate profiles** and add a row for each target. Select **Also
evaluate at startup** to evaluate the action once after VP restores its
selections at launch.

## Build

From the repository root:

```powershell
.\scripts\bootstrap-config-editor-qt.ps1
& 'C:\Program Files\Microsoft Visual Studio\18\Professional\MSBuild\Current\Bin\amd64\MSBuild.exe' `
  .\src\VideoProcessor-Config\VideoProcessor-Config.vcxproj `
  /m /p:Configuration=Release /p:Platform=x64
```

Qt Widgets is the editor's implementation framework. The project uses the
pinned user-level Qt kit at `%LOCALAPPDATA%\VideoProcessor\dependencies`, so
all worktrees reuse one download. Set `VP_QT_ROOT` to use a different kit; the
previous ignored repository-local `.dependencies` path remains a compatibility
fallback. `windeployqt` runs after every Release build.

## Run

```powershell
.\src\VideoProcessor-Config\x64\Release\VideoProcessorConfig.exe `
  --config .\VideoProcessor.cfg
```

Supported integration arguments are `--config <path>`, `--owner <HWND>`, and
`--owner-process <PID>`. The owner pair is validated before Config adopts VP's
stable main window as its native transient owner; Config does not use global
always-on-top placement.
The `--page` and `--screenshot` arguments support automated visual review.

## Distribution prerequisite

Config uses the v143 DLL runtime. Its save validation takes a `std::mutex`, so a
14.44 build can crash on Apply/OK with an older 14.29 MSVCP140 even though the v142
VP host works. Distribute through `tools/package_release.ps1`; its runtime setup
and official installer are required parts of the ZIP. Users must run
`SETUP-RUNTIME.cmd` before Config. See [release packaging](../../docs/VP-0107_RELEASE_LAYOUT.md).
