Character and animation assets of the TPS sample (the build copies this folder to
bin/content/tps_sample/mixamo/):

  character.glb  - Skinned character in T-Pose
  idle.glb       - Standing Idle
  walk.glb       - Walking (in place)
  run.glb        - Running (in place)
  jump.glb       - Jump (in place)
  fall.glb       - (Optional) Falling Idle
  land.glb       - (Optional) Landing

Ship .glb. Shipping builds have no FBX importer (MOSAIC_ENABLE_IMPORTERS=OFF).

To use your own Mixamo downloads (FBX Binary; the character "With Skin", clips
with or without skin, "In Place" checked), cook them with a development build of
mosaic-cook and do not keep the .fbx files here, since the sample prefers them
over the .glb files:

  mosaic-cook cook-mesh character.fbx character.glb
  mosaic-cook cook-mesh idle.fbx idle.glb --skeleton character.fbx

Repeat the second command for walk, run, jump, fall and land. --skeleton names
the character the clip drives; the output then holds only its joints and clips.

If there is no character file, mosaic_tps_sample falls back to a built-in
articulated mannequin driven by the same LocomotionComponent.
