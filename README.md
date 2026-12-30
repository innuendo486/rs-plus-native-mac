# Rocksmith+ Native for Mac

Play the Windows version of Rocksmith+ on an Apple Silicon Mac, with a guitar, a bass or a MIDI keyboard.

The app has Steam download the game with your own account and converts it into a Mac program on your computer. It does not use
Wine, Rosetta, a Windows virtual machine or Ubisoft Connect. The game itself is not included.

> **Use at your own risk.** The game connects to Ubisoft's live services, and this is a modified way
> of running it. Ubisoft could suspend or ban your account for using modified software.
>
> This project is not made or supported by Ubisoft. It does one thing: it makes the game run properly on a Mac. It contains no cheats or
> hacks, and no other changes to the game are planned.

## What you need

- a Mac with an M1 or later, and macOS 14.4 or later
- [Steam](https://store.steampowered.com/about/), which is free
- a Ubisoft account, and its e-mail address and password
- about 9 GB of free space, up to 3 GB more while Steam downloads, and about 2 GB for Apple's tools
- an audio interface or a cable for your guitar, a microphone, or a MIDI keyboard

## Install and play

1. **Download the zip file** from the [newest release](https://github.com/innuendo486/rs-plus-native-mac/releases/latest), open it,
   and move Rocksmith+ Native to the Applications folder.
2. **Add Rocksmith+ to your Steam library.** Open Steam on your Mac, sign in, find Rocksmith+ in the store and add it. It is
   free. Steam says that the game is only for Windows and will not install it. That is fine.
3. **Open Rocksmith+ Native and click Install.** It has Steam download the game and then converts it, which takes 10 to 30
   minutes. If Apple's free Command Line Tools are missing, it helps you install them first.
4. **Meanwhile, get a Ubisoft account.** If you already play Rocksmith+ on a phone, a PlayStation or a PC, use that account.
   Otherwise install the Rocksmith+ app on your phone and create the account there. You can also do that at
   [account.ubisoft.com](https://account.ubisoft.com).
5. **Click Play** and sign in on Ubisoft's own page, which the app opens. Use the e-mail address and password of your Ubisoft account, or the
   button of PlayStation, Facebook, Steam, Xbox or Twitch if that account is linked to your Ubisoft account.

After that, open Rocksmith+ Native from the Applications folder whenever you want to play. If you want it in the Dock, choose
**Options > Keep in Dock** from its Dock icon.

macOS stops the app the first time you open it, because it is not registered with Apple. The [install guide](docs/install.md)
shows what to do then, and what to do when something goes wrong.

**All the songs need a subscription.** Without one you get the lessons and a small selection of songs. Subscribe in the
Rocksmith+ app on your phone, with the same Ubisoft account. Ubisoft says that a subscription works on phones, PC and PlayStation.

**Your guitar.** If the game shows MIDI, switch to guitar first. Choose your input in the game's audio settings.
Every channel is listed separately. On a Steinberg UR22mkII, choose **Input 2** for a guitar plugged into the Hi-Z jack.

**For less guitar delay,** the game now uses 64-frame audio by default. Plug your headphones into your audio interface
and select it for sound output on the Mac. Set **PC Settings > Audio Tools > Audio Engine Buffer Size** to **2**
in the game. For even less delay, try **Sound delay > Very short**, then **Minimum** in Rocksmith+ Native.

If you hear crackles, gaps or a change in pitch, choose a safer **Sound delay** setting or uncheck
**Rocksmith+ Native > Use 64-frame game audio** to return to 128 frames. Restart the game after changing either setting.

**Rocksmith Workshop**, for making your own arrangements, is installed too. Open it from the game: choose **Settings**, then
**Rocksmith Workshop**. Keep the game open while you use it. It needs a subscription. Save your arrangement locally.
[Ubisoft's guide](https://www.ubisoft.com/en-us/game/rocksmith/plus/rocksmith-workshop/tutorials/basics) explains
how to publish it from **My Projects** in the Creator Portal.

**Your Ubisoft password** goes only to Ubisoft and is not saved. If you choose to stay signed in, the Mac's Keychain keeps a sign-in
token from Ubisoft instead.

## What is missing

These parts of the Windows version are not in this one:

- **Buying or changing a subscription.** Use the Rocksmith+ app on your phone.
- **Ubisoft Connect's own features:** its overlay, friends, invitations, achievements and rewards.
- **Saved settings in Ubisoft's cloud.** They stay on this Mac. Your profile and song results are kept by Ubisoft as usual.
- **Web pages.** When the game wants to open one, nothing happens.

Not tried yet:

- macOS versions before 27
- signing in through Steam, Xbox or Twitch (PlayStation and Facebook work), and creating an account in the app
- a new Ubisoft account that was never used with Rocksmith+ on a PC
- publishing an arrangement saved on the Mac through the Creator Portal

## More

[What is new](docs/progress.md), [what is planned](PLAN.md), and for developers [building it and how it works](docs/development.md).
