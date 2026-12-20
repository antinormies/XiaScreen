# XiaScreen Android design review

- [Android design review PDF](XiaScreen-Android-Review.pdf) covers the setup and session flows, reusable components, and visual foundations.
- [Android screen concepts PDF](XiaScreen-Android-Screens.pdf) shows all eight screens at phone size for closer review.
- [Jetpack and Android skills](jetpack-skills.md) records the selected Google guidance and how to install it in this repository.

The PDFs use illustrative readings and follow the [Android design section of the validation plan](../../plans/validation-android.plan.md#android-design-for-review). The native Jetpack Compose implementation lives in the [Android app module](../../../app/).

## Regenerate the PDFs

From the repository root, use Node.js, npm, and a local Chrome or Chromium installation. The generator dependencies live under `build/android-review`.

```sh
npm install --prefix build/android-review --no-fund --no-audit --ignore-scripts --no-save \
  @fontsource/inter@5.3.2 @fontsource/ibm-plex-mono@5.3.2 playwright-core@1.66.1
node docs/design/android/review.mjs
```

If Chrome is installed outside `/usr/bin/google-chrome-stable`, set `CHROME_BIN` to its executable path.
