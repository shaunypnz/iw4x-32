#pragma once

namespace Components
{
  // IW4x-32: room for the scripts of 128 players. The engine's script variables live in one block with places for
  // 36,865 objects (threads, structs, arrays) and 102,402 fields; at a little over 50 players it is full and the
  // server stops. This moves the block and gives it 65,533 objects and four field banks instead of two, by rewriting
  // the operands of the script VM from the generated src/Game/IW4x32X64ScriptPool.hpp, each one checked against its
  // stock bytes first. Scripts see no difference. See iw4x32/tools/gen_x64_script_pool.py for the layout.
  class IW4x32ScriptPool : public Component
  {
  public:
    IW4x32ScriptPool();

    // The other components have installed their hooks by now: none of them may sit on one of our sites.
    static void VerifyAfterLoad();

    // The moved block; its entries are 24 bytes.
    static const void* Block();

    // Ends the program: the game image is not the one this was made for.
    [[noreturn]] static void Refuse(const std::string& what);

    // Memory for the stack of a waiting thread; the game's own function frees it.
    static void* AllocStack(int size);

    struct Usage
    {
      int objects, objectsMax;
      int fields, fieldsMax;
      int bank[4]; // fields per bank
    };

    // Counts the entries in use. Reads the whole block (a few milliseconds): not for every frame.
    static Usage Count();
  };
}
