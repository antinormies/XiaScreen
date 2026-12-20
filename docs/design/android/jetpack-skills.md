# Jetpack and Android skills for XiaScreen

Reviewed Google’s Android skills on 20 December 2026 against the [Android validation plan](../../plans/validation-android.plan.md#android-design-for-review) and the [screen designs](README.md). The [pinned revision](https://github.com/android/skills/commit/8e780adf75c24cefcd8d0f239c4b9cd0a4227724) was committed on 17 December 2026 at 10:03:35 UTC and publishes plugin version `1.0.28`. The upstream tree and its Codex manifest both list 44 skills. [Google Android skills](https://developer.android.com/tools/agents/android-skills).

## Selected skills

| Skill | Apply to XiaScreen |
| --- | --- |
| [Edge-to-edge](https://github.com/android/skills/blob/8e780adf75c24cefcd8d0f239c4b9cd0a4227724/system/edge-to-edge/SKILL.md) | Enable edge-to-edge in the activity. Apply and consume insets once so the header, scrollable setup content, actions and sheets stay usable with gesture and three-button navigation. Check system bar icon contrast in light and dark themes. |
| [Adaptive Compose](https://github.com/android/skills/blob/8e780adf75c24cefcd8d0f239c4b9cd0a4227724/jetpack-compose/adaptive/SKILL.md) | Apply the state preservation and resizability guidance to narrow screens, landscape and split-screen. Use saveable scroll state, content-driven reflow and wrapping at 200% font scale. The approved designs call for compact mobile screens with a responsive single-pane layout. |
| [Compose performance](https://github.com/android/skills/blob/8e780adf75c24cefcd8d0f239c4b9cd0a4227724/jetpack-compose/jetpack-compose-performance/SKILL.md) | Read `references/effects-and-threading.md` and `references/state-and-stability.md` when reviewing diagnostics. Collect the polling flow with `collectAsStateWithLifecycle()`, stop upstream polling when the UI stops, keep HTTP and parsing off the main thread and scope counter updates to the affected content. |
| [Testing setup](https://github.com/android/skills/blob/8e780adf75c24cefcd8d0f239c4b9cd0a4227724/testing/testing-setup/SKILL.md) | Use fake status sources and clocks for JUnit and coroutine tests. Use Compose semantics and app state restoration checks for instrumented tests. Exercise retry, back navigation, theme, rotation, 200% text and narrow width. Use emulator captures for the approved light and dark screenshot review. |
| [ANR audit](https://github.com/android/skills/blob/8e780adf75c24cefcd8d0f239c4b9cd0a4227724/performance/anr-audit-and-fix/SKILL.md) | Trace any suspected blocking dashboard work to its calling dispatcher and verify how it blocks. Review connect and read timeouts, cancellation and retry around the status endpoint. |
| [Android profiler](https://github.com/android/skills/blob/8e780adf75c24cefcd8d0f239c4b9cd0a4227724/profilers/android-profiler/SKILL.md) | Use the recording and system trace workflows when checking startup, UI jank and repeated composition on a release-equivalent build. Review setup before running any Perfetto helper and keep traces in ignored build output. |
| [Permissions security](https://github.com/android/skills/blob/8e780adf75c24cefcd8d0f239c4b9cd0a4227724/security/android-permissions-security/SKILL.md) | Review the merged manifest for least privilege. The app needs `INTERNET` for the read-only ADB reverse endpoint. Scope HTTP to loopback and check component exports during manifest review. |

This fresh module uses current [AGP release notes](https://developer.android.com/build/releases/gradle-plugin) and the [built-in Kotlin guide](https://developer.android.com/build/migrate-to-built-in-kotlin) for setup. The companion has one activity and a compact UI flow. Save panel state across recreation and use native Back behavior for settings, troubleshooting and the diagnostics sheet. Navigation 3 and Navigation Event target apps with additional destination or Back handling needs. The permissions audit covers the launcher’s manifest exposure. ADB and Gradle cover device and build operations. The R8 and JNI skills apply to shrinker configuration and native bindings respectively. XML, iOS and TV migration, Ink, CameraX, Media3 Cast, identity, device AI, Play, Glance widgets, automotive, Wear and XR address features outside the companion design.

## Architecture and accessibility references

- Use one `ComponentActivity`, a screen-level `ViewModel`, immutable `StateFlow` and explicit user actions. Use `SavedStateHandle` or `rememberSaveable` for transient UI choices and Preferences DataStore for the durable theme preference. Keep live diagnostics derived from the current bridge sample. [Architecture recommendations](https://developer.android.com/topic/architecture/recommendations), [Compose state saving](https://developer.android.com/develop/ui/compose/state-saving), [Preferences DataStore](https://developer.android.com/topic/libraries/architecture/datastore).
- Use Compose Material 3 and Foundation interaction semantics for the design components. Give actions at least 48 dp touch targets, use selected state on the USB/Wi-Fi control, group a diagnostic label with its value, and announce status changes independently of numeric updates. Verify text wrapping, RTL and TalkBack on the device. [Compose semantics](https://developer.android.com/develop/ui/compose/accessibility/semantics), [Accessibility defaults](https://developer.android.com/develop/ui/compose/accessibility/api-defaults).
- Keep status traffic on the designated `127.0.0.1` address, with cleartext enabled only for loopback in the network configuration. The app’s Wi-Fi setup option provides instructions for wireless debugging and still uses the ADB reverse path for diagnostics. [Network security configuration](https://developer.android.com/privacy-and-security/security-config), [Android 17 local network permission](https://developer.android.com/privacy-and-security/local-network-permission).

## Stable toolchain checked on 20 December 2026

| Area | Versions and requirements |
| --- | --- |
| Build | AGP `9.5.3` supports API 37 and requires Gradle `9.6.0` or later and JDK 17. Android SDK platform `37.1` revision 1, SDK build tools `36.0.0` and OpenJDK `17.0.21.1` were present in the validation workspace. The plan keeps `minSdk` at 29. [AGP compatibility](https://developer.android.com/build/releases/agp-9-5-0-release-notes#compatibility). |
| Kotlin | Use AGP 9 built-in Kotlin and align the Compose compiler plugin with the Kotlin version used to compile. Kotlin `2.4.21` supports Gradle `9.6.0`. JetBrains’ tested AGP range for this Kotlin version extends through `9.3.1`, so verify the `9.5.3` combination with the app build and lint. [Kotlin compatibility table](https://kotlinlang.org/docs/gradle-configure-project.html#apply-the-plugin), [Compose compiler setup](https://developer.android.com/develop/ui/compose/setup-compose-dependencies-and-compiler). |
| Compose | Stable `androidx.compose:compose-bom:2026.12.00` covers UI, Foundation, Runtime and Compose UI tests at `1.13.1` and Material 3 at `1.5.0`. The BOM goes in production and instrumented-test configurations. The Compose `1.13.1` AAR metadata requires `compileSdk` 37.1. The app targets API 37. [Setup and requirements](https://developer.android.com/develop/ui/compose/setup-compose-dependencies-and-compiler), [BOM mapping](https://developer.android.com/develop/ui/compose/bom/bom-mapping). |
| Other Jetpack | Activity Compose `1.13.1`, Core KTX `1.20.0`, Lifecycle Runtime Compose and ViewModel KTX `2.11.1`, Preferences DataStore `1.3.0`, AndroidX Test runner `1.7.0` and ext:junit `1.3.0`. These are versioned separately from the Compose BOM. [AndroidX releases](https://developer.android.com/jetpack/androidx/versions), [AndroidX Test releases](https://developer.android.com/jetpack/androidx/releases/test). |

Apply the upstream examples to the project’s existing Gradle and test entry points. The build uses stable dependencies. Use Compose previews and device captures for visual review and choose preview-only adaptive or screenshot APIs only if that work is explicitly scoped.

## Install the selection in this checkout

From the repository root, run this Bash block. It reads the repository, revision and skill paths from [jetpack-skills.lock](jetpack-skills.lock), preserves each skill’s upstream references and license, and creates project-local skill directories. The source Git object store and temporary extraction live under `build/`. The generated skill directories under `.agents/skills/` are ignored and available to project-local agents in a new session.

```bash
(
  set -euo pipefail
  mapfile -t selection < docs/design/android/jetpack-skills.lock
  upstream=${selection[0]}
  revision=${selection[1]}
  skill_paths=("${selection[@]:2}")
  source_dir=build/android-skills
  skills_dir=.agents/skills

  mkdir -p "$source_dir" "$skills_dir"
  for path in "${skill_paths[@]}"; do
    target="$skills_dir/${path##*/}"
    if [[ -e "$target" || -L "$target" ]]; then
      printf 'Skill already exists at %s\n' "$target" >&2
      exit 1
    fi
  done

  if [[ ! -d "$source_dir/.git" ]]; then
    git -C "$source_dir" init --quiet
  fi
  if ! git -C "$source_dir" cat-file -e "$revision^{commit}" 2>/dev/null; then
    git -C "$source_dir" fetch --quiet --depth=1 --no-tags "$upstream" "$revision"
  fi

  staging=$(mktemp -d build/android-skills-install.XXXXXX)
  trap 'find "$staging" -depth -delete' EXIT
  git -C "$source_dir" archive "$revision" LICENSE.txt "${skill_paths[@]}" |
    tar -xf - -C "$staging"
  for path in "${skill_paths[@]}"; do
    bundle="$staging/$path"
    target="$skills_dir/${path##*/}"
    cp "$staging/LICENSE.txt" "$bundle/LICENSE.txt"
    mv -nT -- "$bundle" "$target"
    test ! -e "$bundle"
    printf 'Installed %s/SKILL.md\n' "$target"
  done
)
```
