// IW4x-32: photo mode in theater (demos only). Pause a demo, fly the camera, set the
// picture, and save it to screenshots/. Never touches a live match: every entry point
// checks demoplaying first. This part is the automated pipeline only: the dvar
// photo_selftest records a short demo, reads it back, and saves one picture.

#pragma once

namespace Components
{
  class IW4x32PhotoMode : public Component
  {
  public:
    IW4x32PhotoMode();

    // True while photo mode is up (theater only).
    static bool Active();

    // The picture: capture the back buffer and write screenshots/<name>.bmp. Prints
    // IW4X32_PHOTO;saved;WxH only after the file is really on disk, and
    // IW4X32_PHOTO;failed;<why> when it is not.
    static void Save(const char* name);

    // Toggle() and the interactive controls come with the next part; Selftest() is
    // the command form of the photo_selftest dvar, which drives the pipeline itself.
    static void Toggle();
    static void Selftest();
  };
}
