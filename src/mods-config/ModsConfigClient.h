#pragma once

/*
 * ROCK Emitters' client of Mods Config FO4 VR's native API. ModsConfigFO4Api.h
 * beside it is Mods Config's own client header, copied as is, as Mods Config asks
 * of every mod: refresh it from Mods Config's src/api/ when its API grows, never
 * edit it.
 *
 * The client connects under "ROCK_Emitters", the modName of the config spec
 * (data/mod/ModsConfigFO4/Config/ROCK_Emitters/spec.json). Each change of a
 * `live` setting becomes a preview value in EmitterConfig, laid over the file's
 * value without writing it; its Discard or the menu closing ends it, and a Save
 * ends every preview and reads the file at once. The modVersion state gives the
 * page its version line. Without Mods Config nothing is called.
 *
 * Threads: Mods Config calls on the game's main thread, and connect runs there,
 * from F4SE's kPostLoad. EmitterConfig hands each request to its settings thread.
 */

namespace rock_emitters::mods_config_client
{
    // From F4SE's kPostLoad on, once: adds the client's entries and connects.
    void connect() noexcept;
}
