# S4-Mod-Framework-EX
A framework for making engine level modifications to S4 League.

This is a project focused on engine level modifications to S4 Leauge. This system is designed for the creation of plugins that modify the game in ways existing modding tools cannot. The goal is to extend the game's modding limitations.

Below is some examples the framework is designed to support:
- Adding new game modes
- Botmatch support
- Advanced debugging
- Changes to game physics
- Client bugfixes
- Framerate, fov & other qol features

This framework relies a specific branch of the following S4 Server Emulators to run:
- [Netsphere Pirates Season 1 Extended - Custom game modes branch](https://github.com/shanzenos/NetSphere-Pirates-Season-1-Extended/tree/custom-gamemodes)

This system is built to be modular, with the main loader containing an API for building additional plugins. Plugins a user wants to run are stored within the folder of the same name in the client. Plugins must be validated based off what's added on the server-side plugin list. 

Some example plugins/mods are included in this project, such as:
- Client Logger (Detailed client & plugin logging)
- Gun Game (New gamemode)
- Bot Match Support (Added bot match support to all base game modes & gun game)

You can build new plugins for the system by referencing these and the example plugins in the project, and submit new plugins via PR.
