//! Which Graphics Filtering Adrenaline's display loop gets
//! (vita/src/menu.rs reads and writes the setting, this decides).
//!
//! We draw into the loop's scene. With "Original", and with the direct
//! sharp scale, the loop has no scene: nothing of ours is drawn, whatever
//! the capture delivers. So while the renderer is on in a PSP game, the loop
//! gets Bilinear, in memory only; the user's choice is kept apart and is
//! what the settings file gets.
//!
//! With our entry in Adrenaline's Settings, the menu's Graphics Filtering
//! edits the kept choice, never the loop's setting. Without it (Adrenaline's
//! Settings not found, 2026-12-22: 1197 of 1200 God of War frames captured,
//! none drawn) the menu edits the loop's setting itself, so the user's choice
//! must be back there whenever that menu may be open (issue #1: Original was
//! turned into Bilinear at once): in a game while Adrenaline holds the
//! game's pause, and always in the XMB, where its menu pauses nothing.

/// Adrenaline draws nothing (`GraphicFilterMode::FILTER_ORIGINAL`).
pub const ORIGINAL: u8 = 0;
/// Adrenaline's own smooth picture (`GraphicFilterMode::FILTER_BILINEAR`).
pub const BILINEAR: u8 = 1;
/// "Sharp bilinear without scanlines": with smoothing off a direct scale,
/// drawn without the GPU.
const SHARP: u8 = 5;

/// What decides the filter, read together.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Situation {
    /// "Enabled" in NativeRes Options.
    pub renderer_on: bool,
    /// Our options screen is open (drawn into the loop's scene too).
    pub options_open: bool,
    /// Adrenaline's "Smooth Graphics" is off.
    pub no_smooth: bool,
    /// A PS1 game, or homebrew drawing at the Vita's resolution.
    pub not_psp_picture: bool,
    /// Our entry is in Adrenaline's Settings.
    pub has_entry: bool,
    /// Adrenaline's menu holds the game's pause.
    pub menu_paused: bool,
    /// The XMB runs and the display loop has seen it (it forgets the quit
    /// game's last frame then, for which it must draw once more).
    pub xmb_seen: bool,
}

impl Situation {
    /// Adrenaline's menu may be open and edit the loop's own setting.
    fn menu_may_edit(&self) -> bool {
        !self.has_entry && (self.menu_paused || self.xmb_seen)
    }
}

/// The filter for the display loop, given the user's choice.
pub fn drawn_filter(user: u8, now: Situation) -> u8 {
    let draws_nothing = user == ORIGINAL || (user == SHARP && now.no_smooth);
    let needs_scene = now.renderer_on || now.options_open;
    if draws_nothing && needs_scene && !now.not_psp_picture && !now.menu_may_edit() {
        BILINEAR
    } else {
        user
    }
}

/// The user's choice: `kept`, unless the setting isn't what we last put
/// there (`last_set`, None: nothing yet). Then someone else set it.
pub fn user_choice(kept: u8, current: u8, last_set: Option<u8>) -> u8 {
    if last_set == Some(current) {
        kept
    } else {
        current
    }
}

/// A game this many frames further than when its pause was asked for isn't
/// paused: the resume went unseen (a state loaded from the menu, a game
/// quit there). More than the frames still on their way to the capture.
const FRAMES_PAST_A_PAUSE: u32 = 30;

/// Whether a pause asked for at frame `paused_at` still holds at `frames`.
pub fn pause_holds(paused_at: u32, frames: u32) -> bool {
    frames.wrapping_sub(paused_at) < FRAMES_PAST_A_PAUSE
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Adrenaline's setting with menu.rs' `sync` around it.
    struct Setting {
        byte: u8,
        user: u8,
        last_set: Option<u8>,
    }

    impl Setting {
        fn new(byte: u8) -> Self {
            Setting { byte, user: ORIGINAL, last_set: None }
        }

        fn sync(&mut self, now: Situation) -> u8 {
            self.user = user_choice(self.user, self.byte, self.last_set);
            self.byte = drawn_filter(self.user, now);
            self.last_set = Some(self.byte);
            self.byte
        }
    }

    const GAME: Situation = Situation {
        renderer_on: true,
        options_open: false,
        no_smooth: false,
        not_psp_picture: false,
        has_entry: false,
        menu_paused: false,
        xmb_seen: false,
    };

    /// God of War, 2026-12-22: Original, no Settings entry.
    #[test]
    fn a_game_is_drawn_without_our_settings_entry() {
        let mut setting = Setting::new(ORIGINAL);
        assert_eq!(setting.sync(GAME), BILINEAR);
        assert_eq!(setting.sync(GAME), BILINEAR);
        assert_eq!(setting.user, ORIGINAL, "the file keeps the user's choice");
    }

    /// Issue #1: Adrenaline's menu must show and keep what the user picks.
    #[test]
    fn adrenalines_menu_edits_the_users_choice() {
        let menu = Situation { menu_paused: true, ..GAME };
        let mut setting = Setting::new(ORIGINAL);
        setting.sync(GAME);
        assert_eq!(setting.sync(menu), ORIGINAL);
        for choice in [BILINEAR, 2, ORIGINAL] {
            setting.byte = choice;
            assert_eq!(setting.sync(menu), choice, "changed under the menu");
            assert_eq!(setting.user, choice);
        }
        assert_eq!(setting.sync(GAME), BILINEAR);
        assert_eq!(setting.user, ORIGINAL);
    }

    /// In the XMB nothing says whether the menu is open.
    #[test]
    fn the_xmb_has_the_users_choice_once_the_loop_saw_it() {
        let mut setting = Setting::new(ORIGINAL);
        setting.sync(GAME);
        assert_eq!(setting.sync(Situation { xmb_seen: true, ..GAME }), ORIGINAL);
        assert_eq!(setting.sync(GAME), BILINEAR);
    }

    /// With our entry the menu edits the kept choice: the loop's setting
    /// stays, menu or not.
    #[test]
    fn with_our_entry_the_loop_always_draws() {
        let entry = Situation { has_entry: true, menu_paused: true, xmb_seen: true, ..GAME };
        assert_eq!(drawn_filter(ORIGINAL, entry), BILINEAR);
    }

    #[test]
    fn filters_that_draw_and_pictures_not_ours_are_left_alone() {
        for filter in 1..=5 {
            assert_eq!(drawn_filter(filter, GAME), filter);
        }
        assert_eq!(drawn_filter(SHARP, Situation { no_smooth: true, ..GAME }), BILINEAR);
        assert_eq!(drawn_filter(ORIGINAL, Situation { not_psp_picture: true, ..GAME }), ORIGINAL);
        let off = Situation { renderer_on: false, ..GAME };
        assert_eq!(drawn_filter(ORIGINAL, off), ORIGINAL);
        assert_eq!(drawn_filter(ORIGINAL, Situation { options_open: true, ..off }), BILINEAR);
    }

    #[test]
    fn a_running_game_ends_a_pause_whose_resume_went_unseen() {
        assert!(pause_holds(100, 100));
        assert!(pause_holds(100, 103), "frames still on their way");
        assert!(!pause_holds(100, 130));
        assert!(pause_holds(u32::MAX, 2));
    }
}
