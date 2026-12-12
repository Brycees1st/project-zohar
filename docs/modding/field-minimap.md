# Field minimap for Episodes II and III

The minimap shows nearby walkable floors and character markers in the top-right corner during exploration. The white arrow shows the party leader's position and facing. The map follows the leader as they move.

To make a minimap mod, create a mod folder with a `mod.toml` such as this one for Episode II.

```toml
id = "field-minimap"
name = "Field Minimap"
version = "1.0"
game = "x2"
```

In that folder, create `files/zohar/x2/field-minimap.txt`. The file can contain any text. For Episode III, use `x3` in the path and the manifest.

Enable the mod through the [launcher's Mods screen](installing-mods.md). You can also pack the folder with `zmod pack`. The minimap needs a build of Project Zohar that includes field minimap support for that episode.
