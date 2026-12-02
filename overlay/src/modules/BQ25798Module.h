#pragma once
/**
 * Remote settings for the BQ25798 solar charger over the mesh: text DMs such as "bq status" or
 * "bq ichg 1200" from a node whose key is in this node's Security -> Admin keys.
 * See BQ25798Module.cpp.
 */

/// Called from setupModules() (inserted by scripts/apply_overlay.py). Creates the module only
/// if the charger was found at boot and the build has remote commands enabled.
void bq25798SetupModule();
