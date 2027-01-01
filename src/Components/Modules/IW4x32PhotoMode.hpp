// IW4x-32: photo mode part 2 - the interactive controls on top of the part 1
// capture pipeline. Photo mode is a theater-only feature: it activates only
// while a theater demo plays back (activating pauses it) and refuses to start
// in a live match. The state machine (active/inactive), the input handling and
// the save-at-2x capture live here; the per-frame hooks (key funnel, camera /
// time-speed seam, HUD suppression) are detours installed by the .cpp.
#pragma once

namespace Components
{
  class IW4x32PhotoMode : public Component
  {
  public:
    IW4x32PhotoMode();

    // Part 1 API (unchanged contract): the selftest and the single-shot save.
    static bool Active();
    static void Save(const char* name);
    static void Toggle();
    static void Selftest();

    // Part 2 API.
    enum class Mode
    {
      Inactive,
      Active,
    };

    static Mode GetMode();

    // The saved setting (iw4x32_photoMode, Options > IW4X-32 GRAPHICS). While it
    // is off photo mode is completely inaccessible - the key funnel, the photo
    // command, the photo_mode dvar, the gamepad controls and the selftest all
    // refuse, and the game behaves as if the feature were not here. It is read
    // live, so turning it off while the mode is active drops out of it.
    static bool Enabled();

    // True while a theater demo is playing back AND the saved setting is on.
    // Photo mode activates on that state and nowhere else - activating pauses
    // the playback - and a live match always refuses.
    static bool CanActivate();

    // Playback rate of the paused demo, 0.0 (frozen) .. 1.0 (real time).
    // Photo mode only ever touches this while it is active.
    static float GetTimeScale();
    static void SetTimeScale(float scale);
    static void NudgeTimeScale(float delta);

    // HUD hide toggle and the key-hints overlay toggle.
    static bool IsHudHidden();
    static void ToggleHud();
    static bool AreHintsVisible();
    static void ToggleHints();

    // Free-fly camera state, in world units and degrees. The Mutable views
    // exist for the free-fly integrator in the .cpp; nothing else moves the
    // camera behind the mode's back.
    static const float* GetCameraOrigin();
    static float* GetCameraOriginMutable();
    static const float* GetCameraAngles(); // pitch, yaw, roll
    static float* GetCameraAnglesMutable();
    static float GetCameraFov();
    static void NudgeFov(float delta);
    static void ResetCamera();

    // Single-value camera accessors the input handling uses.
    static float GetCameraPitch();
    static float GetCameraYaw();
    static float GetCameraRoll();
    static void SetCameraPitch(float value);
    static void SetCameraYaw(float value);
    static void SetCameraRoll(float value);

    // Depth-of-field focus distance (world units); 0 keeps the engine's own.
    static float GetFocusDistance();
    static void NudgeFocus(float delta);

    // Input plumbing: the CL_KeyEvent detour funnels every key through here
    // while the mode is active; the client tick integrates movement and mouse
    // look (held keys and the mouse deltas stay inside the .cpp).
    static void OnKey(int key, bool down);

    // Gamepad input: the client tick reads the controller runtime's latest
    // frame (left stick flies, right stick looks, the triggers roll, the face
    // buttons and bumpers drive fov / save / hide-hud and friends) and folds
    // it into the same camera state the keys drive. Held-stick and trigger
    // edges stay inside the .cpp; nothing here moves the camera behind the
    // mode's back.
    static void PollGamepad();

    // Writes the camera, FOV, DOF and time-scale overrides into the local
    // client's globals. Called from the CL_SetCGameTime detour after the
    // engine has adjusted its own frame time.
    static void ApplyFrameOverrides();

  private:
    static Mode mode_;
    static bool hudHidden_;
    static bool hintsVisible_;
    static float timeScale_;
    static float cameraOrigin_[3];
    static float cameraAngles_[3]; // pitch, yaw, roll, degrees
    static float cameraFov_;
    static float focusDistance_;
    static bool TryActivate();
    static void Deactivate(const char* why);
  };
}
