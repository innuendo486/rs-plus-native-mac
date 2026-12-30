# Installing Rocksmith+ Native

**You need**

- a Mac with an Apple Silicon processor (M1 or later) and macOS 14.4 or later
- [Steam](https://store.steampowered.com/about/) on this Mac, signed in, with Rocksmith+ added to the library. It is free. Steam
  will not install it on a Mac, and does not have to
- a Ubisoft account, and its e-mail address and password: the one you already play Rocksmith+ with, or a new one. Create it in
  the Rocksmith+ app on your phone, or at [account.ubisoft.com](https://account.ubisoft.com). You can do that while the game is
  being converted
- Apple's Command Line Tools, which are free. The app helps you install them if they are missing
- about 9 GB of free space, up to 3 GB more on the disk that Steam downloads to, and about 2 GB for Apple's tools
- a guitar with an audio interface or a cable, a microphone, or a MIDI keyboard

**Use at your own risk.** The game connects to Ubisoft's live services, and this is a modified way of running it. Ubisoft
could suspend or ban your account for using modified software.

## Open it the first time

The app is not registered with Apple, so macOS stops it once.

1. Download the zip file from the [newest release](https://github.com/innuendo486/rs-plus-native-mac/releases/latest), open it, and move **Rocksmith+ Native** to the Applications folder.
2. Open the app. macOS says that it cannot check it. Click **Done**, not Move to Bin.
3. Open **System Settings → Privacy & Security** and scroll down to Security. Next to the line about Rocksmith+ Native, click
   **Open Anyway** and confirm with your password. On macOS 14 you can instead hold Control, click the app and choose Open.

This can look a little different on macOS versions before 27, where it is not tried yet.

macOS asks this once, not again after the app's own updates.

## Install the game

1. Click **Install**. If the app says that Apple's Command Line Tools are missing, click **Install Apple's Tools**, then
   **Install** in the window that Apple opens, and accept Apple's licence. This can take a while. The app goes on by itself when
   they are there. You do not need Xcode, Homebrew or Terminal.
2. Steam opens if it is not running and downloads the Windows version of the game. If the app needs
   something from you, such as signing in to Steam, it says so and goes on by itself after that.
3. The app converts the game for your Mac. This takes 10 to 30 minutes and uses the whole processor. You can stop it and go on
   later. The bar shows how far the whole installation is, and **Show Details** what it is doing right now.
4. Click **Play** and sign in on Ubisoft's own page, which the app opens. Use the e-mail address and password of your Ubisoft account, not those of Steam, or
   the button of PlayStation, Facebook, Steam, Xbox or Twitch if that account is linked to your Ubisoft account already. If the page goes back to its form after a
   check that you are not a robot, click the same button again. If the page does not work, click **Page not working? Sign in by e-mail** under it. The password goes
   only to Ubisoft and is not saved. If you choose to save the login, a sign-in token from Ubisoft is kept in the macOS Keychain.
   macOS may ask whether the app may use the microphone: that is how it hears your guitar.

## Playing

- Open **Rocksmith+ Native** from the Applications folder and click **Play**. A game icon that you kept in the Dock works too.
- When there is a new version, the app offers it before you play. Some updates have to convert the game again. Until that is done,
  **Play the Old Version** starts the one you had.
- **Rocksmith Workshop** opens from the game: **Settings**, then **Rocksmith Workshop**. Keep the game open while you use it. It
  needs a subscription.
- Choose the guitar's input in the game's own audio settings. Every channel of an audio interface is an input of its own.
- The game uses 64-frame audio by default. To switch back to 128 frames, uncheck **Rocksmith+ Native → Use 64-frame game audio** before clicking **Play**.
- The window can be resized. The green button makes it full screen.
- **Rocksmith+ Native → Sign Out of Ubisoft** forgets the saved sign-in.

## Subscribing

Nothing can be bought in this app. Subscribe in the Rocksmith+ app on your phone, signed in with the same Ubisoft account, then
quit the game on the Mac and start it again. Ubisoft lists the
[other ways to subscribe](https://www.ubisoft.com/help/rocksmith-plus/purchases-and-rewards/article/purchasing-your-rocksmith-subscription/000103019).
Manage or cancel a subscription where you bought it.

## If something goes wrong

- Apple's tools do not install, or their window does not open: open Terminal, type `xcode-select --install`, press Return and
  follow Apple's window.
- "Update Apple's Command Line Tools": open **System Settings → General → Software Update** and install the update for them.
- The game itself does not need Apple's tools, only installing and updating it do.
- The installation failed: click **Try Again**. It goes on where it stopped. If it fails again, choose **Help → Show Installation Log** and add the file
  `install.log` to a new [issue](https://github.com/innuendo486/rs-plus-native-mac/issues). It has every step, what your Mac is and what went
  wrong. Your user name and passwords are not in it, but the names of other disks and folders that you chose can be, so have a look first: issues are public.
- The game does not start, or stops by itself: choose **Help → Show Log of the Last Start** and add the file `play.log` to an issue in the same way.
  It has the end of the game's own log, and names the folder with all of it.
- "This Steam account does not have Rocksmith+": add the game to the account in Steam, or change to the account that has it.
- To remove everything, delete the app and the folder `~/Library/Application Support/Rocksmith+ Native`, or the one you chose.
