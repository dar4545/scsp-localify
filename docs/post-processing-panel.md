# Post-processing effects

Check **Post-processing effects** in the plugin GUI to open the panel. It follows the game's base camera when active and falls back to Unity's main camera. Click an effect's name or type to lock or release it. Use its checkbox to turn it on or off. Locks continue to apply while the window is closed.

## What the installed game exposes

The type, interface, field, and method tables in `imasscprism_Data/il2cpp_data/Metadata/global-metadata.dat` identify two paths.

| Path | Evidence in the installed game | Implication for the list |
| --- | --- | --- |
| Universal Render Pipeline (URP) | 24 types in `Unity.RenderPipelines.Universal.Runtime.dll` derive from `VolumeComponent` and directly implement `IPostProcessComponent`. They include Bloom, Depth of Field, Vignette, Glitch, LdrBloom, Paraffin, RadialBlur, ScreenEdgeColor, and SoftOverlay. The game's `PostProcessPass` has fields and setup methods for the last six. | Identify the volume and its post-processing components during interpolation. Default stack entries can exist even when a scene makes no use of them. |
| Legacy post-processing (PPv2) | 13 types in `Unity.Postprocessing.Runtime.dll` derive directly from `PostProcessEffectSettings`. Names overlap with URP. PRISM also ships `PPV2RendererPass` and `SplitScreenPPV2ApplyPass`. | Check the legacy layer for contributing source settings during its render. Include the pipeline in row identity so two Bloom entries cannot control each other. |

The plugin already [enumerates IL2CPP classes](../src/stdinclude.cpp), [reads the current URP volume stack for shadows](../src/tools/lighting.cpp), and [reads and writes Depth of Field optics](../src/hook.cpp) for free camera and motion playback. The existing optics hook delegates the final enabled decision to the game. PRISM also has shader-driven features such as `MonochromeVolumeManager.SetShaderParameters`, which would need separate recognition if included.

## Panel behavior

The three resizable columns are **Effect name/path**, **Type**, and **On/off**. Profiles appear first. The category filter changes only the table. **Profiles** includes both URP and PPv2 sources. Legacy profile names carry a `(PPv2)` suffix. The Color category groups URP profiles containing only recognized color adjustments. Mixed or other URP profiles appear under Effect. These categories describe the components and can differ from the game's filter tabs.

Click a row to lock its current state. The checkbox becomes editable, and a card appears below the table. Release the card or click the row again to clear its edits. Locks retain their values throughout the game process, including across MV restarts, scene changes and timeline replacements. Only an initialized 3D MV with a stage ID and timeline can create temporary lights or private URP volumes. Other modes retain the locks and apply them to matching native sources. Resource-dependent locks wait for a matching source. Paste leaves existing locks intact.

In a 3D MV, **All** includes loaded stage, particle and canvas effects between cues. Lock an unchecked row to mute it before it appears. Check **Active or locked only** to hide idle, unlocked cues. Profiles still appear when contributing or locked. **Lighting → Stage light effects** shares the same switches for names containing light, spot, beam, laser or flare. The Post-processing list has no such name filter.

The panels display song IDs at the end of effect and texture names. For example, `ef_Lv_098_stage_smoke_asset` appears as `stage_smoke_asset_ef_Lv_098`. The game and saved slots keep the original identifiers.

### Finding a texture

Use **All** and search for a texture, effect, source or field name. Hover over a result to see its source. The control depends on how Unity uses the texture.

- **Texture** lists individual texture inputs on post-processing components. The plugin checks the Unity value type of each parameter in URP and PPv2. In an MV, an empty input appears under its field name while its volume is being evaluated. Clear **Active or locked only** to see it. Lock the input and uncheck it to skip this volume's assignment. The lock stays on the same input as its image changes. Checking it again lets the game supply the image. An earlier volume's texture can still show through.
- **Stage**, **Particle** and **Canvas** results include the main texture names of the MV effect's shared materials or UI graphics when available. These names refresh about once a second while the panel is open. Use the owning effect's switch to hide the group. Other users of the same image keep rendering.

The panel does not enumerate every shader property, per-renderer property block, global texture or intermediate render target. A texture can serve as a mask, lookup table or offscreen image. Its presence alone does not establish that it draws an overlay.

### Editing profiles

Each contributing volume and profile pair has a single card. Its component sections include disabled members. Edit supported float, integer and color fields independently. Paraffin exposes `color`, `rotate`, `edge0` and `edge1`. Bloom and LdrBloom intensity edits and SoftOverlay weight edits are limited to 0–1. Native values can exceed that range until edited. Numeric fields apply while typing, with zero deferred until the field loses focus or the edit ends.

Edits apply while Unity interpolates the identified source. The plugin restores source fields and override flags after that call, and restores weight and priority after evaluation. A shared list without a unique owner is skipped. The final blended stack has no editor. The camera's post-processing pass confirms URP rows. A contributing profile can still have no visible pixel change, for example when a component has zero intensity.

Stage and particle controls suppress the source's renderers. Frame controls cull the selected frame's canvas renderers. These switches leave simulation and loading to the game. Re-enabling a source resumes its native cue when available. Suppression lasts until the next late update and may affect other cameras rendering those objects in the same frame.

## Photo Studio filters and MV effects

The panel follows contributing profiles and separately checks scene renderers, MV overlays and UI frames. The following findings describe the game's resource and selection paths. The plugin does not load missing filters or start inactive cues.

The installed game's IL2CPP v31 metadata and locally cached Unity scenes, prefabs, profiles, and timelines establish the following paths. Live switching and rendered output still need an in-game check.

### Identifying a filter

Photo Studio's `IDioramaModeModel.get_Filters()` and `IDioramaModeModelExtensions.GetFilterIds(model)` expose selections. Both the Photo Studio callbacks and `LiveMVOverlaySequencer._setFilterAsync(time, effectPlayer, filter)` take a `MstRunwayFilter`. Read its ID, category, name, default flag, and profile or prefab path. Use the category record for the tab label. The MV overlay prefab places its filter selector under `SafeArea/Runway/ShowPauseRunway`.

In three sampled Photo Studio scenes, `DioramaBackgroundBase.filterObject` points to an empty `FilterPostProcess` object. Its presence alone cannot establish that a filter is on. Track the objects and volumes created during selection, then verify them after each asynchronous change. The cached Runway scene `900_DressO` has separate `Volume/Base`, `Volume/Color`, and `Volume/Noise` objects. Color and Noise both start with weight 1 and an empty profile slot. Verify the Effect tab's binding to Noise at runtime.

| Tab | Evidence | Candidate on/off control |
| --- | --- | --- |
| カラー · Color | `900_DressO_PP_LowExposure` contains ColorAdjustments. `Blue` contains LiftGammaGain. | Match the selected profile to the volume that blended into this camera. Skip that volume's contribution while locked off. |
| エフェクト · Effect | `900_DressO_PP_Noise_A` contains Vignette and Glitch. `TV_B` also contains ScreenEdgeColor, Bloom, SoftOverlay, ShadowsMidtonesHighlights, and ColorCurves. | Treat the whole source as one row. Gate its blend before it reaches the stack so other sources of Bloom or Vignette keep working. |
| パーティクル · Particle | Photo Studio exposes `DioramaParticleFilter_{0}.prefab`. The Runway scene contains Bubble, ButterFly, Confetti, Hibiscus, and Sakura under `Contents/Effects/EffectPlayer/FilterEffect`. | Check controller playback, live particles, active children, and enabled renderers. Hide only the source's renderers to preserve simulation. Inspect child volumes separately. |
| フレーム · Frame | `DioramaCommonView` and `LiveMVOverlayView` each hold `currentFrameId` and `filterFrame`. `FilterFrame_37.prefab` has Portrait and Landscape children. | Check the current frame instance, active orientation, graphics and inherited alpha. Hide that frame's graphics and restore native state on release. |

For Color and Effect, use `GetProfileName(sceneName)` and the actual volume reference. Extend the [URP source capture](../src/tools/postProcessingUrp.cpp) to record the owner, profile, blend factor, and active overrides for the displayed camera before applying edits. A nonzero weight or selected ID alone can produce false positives. Handle cached stacks, shared profiles, and profile replacement.

Forcing a missing source on requires loading it. Runway exposes `MvScene.SwitchRunwayFilterAsync` and the MV frame view exposes `UpdateFilterFrameAsync`. Both need the current scene's loading context. Reapplying a filter every frame could restart a load or particle simulation. Keep the lock pending while an instance is unavailable and rebind when it returns.

### Ordinary song MVs

For the pulsing wash across the top of **Fashionable**, select **Canvas**, lock **BPM_light** and leave **On/off** unchecked. The cached scene has three images under `EffectPlayer/Effects_098/ef_Lv_098_Canvas/BPM_light`. They use a mask that fades toward the center of the screen. The [scene scan](../src/tools/postProcessingScene.cpp) groups canvas renderers by the first child under their nearest canvas within the MV effect player. This lets the three colors share a switch while flares and the rainbow ring keep their own switches. The scan includes inactive children and ignores the camera layer mask for these overlays.

For horizontal bands around bright highlights in **Happier**, search **Texture** for `dirtTexture`. Lock and uncheck the **Bloom** and **LdrBloom** texture rows. The cached timeline assigns striped images shown as `Screen_Filter_B_Bloom_tx_Lv_104` and `Screen_Filter_B_tx_Lv_104`. The switches leave the glow intensity alone. Other MVs use the same inputs with different images, including `Noise_Glow_tx_Lv_062` in **VERY BERRY LOVE** and `LensSurfaceDirt01` in **Fashionable**.

To hold the directional light steady, select **Intensity** in **Shared directional settings**. **Intensity Ratio** scales the game's changing value. **Min intensity** and **Max intensity** apply after the game, fixed or ratio setting. A minimum of 0 disables the floor and a maximum of 100 disables the ceiling. These are light intensity values, not percentages. Set either limit on an individual directional light to use its own pair of limits in place of the shared pair.

The six sampled song timelines use effect markers outside the Runway selector. In `mellow.playable`, `ef_Lv_110_heart01`, `ef_Lv_110_particle01`, and `ef_Lv_110_heart02` have authored start times of 28.783, 55.500, and 68.717 seconds. `pioimp.playable` includes `ef_Lv_186_Fog_Camera` and `ef_Lv_186_LensFlare`. A marker identifies a candidate, while playback settings, seeking, and particle lifetime determine what is active.

Follow `MvScene.effectPlayer` into `effectControllerList` and `particalFilterEffectControllerList` (game spelling). Correlate `EffectPlayMarker.effectName` with the live controller and its children. Sample `EffectController.get_IsPlaying()`, `ParticleSystem.get_particleCount()`, renderer state, and `childrenPostProcessVolumes` before applying a lock. Scope identity to scene, owner, and effect so pooled objects cannot inherit unrelated locks. The same marker system also triggers stage lighting and scenery.

For a live check, change one tab at a time in **フォトスタジオ → フォト撮影モード**, including the default selection and an orientation change. Compare the selected ID, bound object, and actual contribution before and after suppressing only that source. Repeat across the song cues above, seek backwards, then release the lock. Test forced-on separately after the game unloads a source.

### VERY BERRY LOVE coverage check

**The plugin cannot switch off every visible effect in this MV.** In the cached `062_VeryBL.unity` scene, the main timeline has 71 effect markers. All 41 distinct marker names match individual `EffectController` objects. The scene has no canvas renderers. Several visible effects use other parts of the stage.

| Source | Expected control |
| --- | --- |
| 13 mesh groups with 223 renderers | **Post-processing → Stage** includes the screen filter, Mucha filter, backgrounds, floor, monitor colors and three lighting groups. The two moving light sets and the spot spheres also appear in **Lighting → Stage light effects**. |
| 25 particle groups | **Post-processing → Particle** covers eight dancer blinks, six hand trails, six hand petal effects and five other petal groups. |
| Three point light groups | **Lighting → Scene lights** lists seven individual lights. The center and side groups each contain two, and the inter group contains three. They have no renderers for Post-processing to hide. |
| `062_VeryBL_PP` | The live camera includes the global volume on layer 8. Its 11 members are Color Adjustments, Depth of Field, Bloom, Tonemapping, Glitch, Vignette, Screen Edge Color, Soft Overlay, Paraffin, Lift Gamma Gain and Chromatic Aberration. The timeline targets ten of them. Tonemapping has no dedicated track. |

The screen filter is a concrete example of a texture outside a post-processing profile. The material on `ScreenFilter_ef_Lv_062` uses `tx_Lv_062_ScreenLDR_R01` in `_MainTex` and `tx_Lv_062_ScreenLDR_L01` in `_SubTex`. The Stage switch hides both together. Search for `ScreenFilter` or the main texture. The installed game's managed metadata exposes `Material.get_mainTexture` but lacks the methods for enumerating all shader properties.

The following sources have no independent switch in either panel.

- The stage's `Stage/Effect` branch contains four meshes for the flash, two glows and a diamond line. All four sit outside the effect player.
- The audience controller receives 404 glow stick animation clips and eight chemical light control clips. These run separately from the moving audience light effect.
- Five movie controllers drive the `MovieMonitor_U_Sphere` screens. For a playback check, the three colored screens have clips from 54.87 to 64.13 seconds. The Mucha monitor controls target different objects.

These counts come from the serialized scene, its director bindings and its main profile. An offline test used the 41 names and their renderer counts with simulated Unity calls. All 248 simulated renderers could be muted and restored. In-game registration, camera selection, particle lifetimes and the final picture still need a playback check.

### Using the song timeline with dynamic panels

Use the timeline internally to identify sources. The [existing clock hooks](../src/hook.cpp#L1715) cache the last timeline controller encountered. Use the active playback owner to identify the session. Photo backgrounds can also own a director, and the game can construct start data before playback.

| Context | Identification | Source for the list |
| --- | --- | --- |
| Ordinary 3D MV | `MvScene.ReceiveParameterAsync` supplies the start data. Check the 3D MV setup path, `isRunway == false`, and the song stage. | Read `liveStartData.get_SceneName()` and `get_MvStage().get_Id()`. Bind to this scene's director, timeline asset and effect player once initialization completes. |
| Runway | `_setup3DMVAsync` has an explicit `isRunway` flag. `RunwayEventStartData` and `MstRunwayStage` identify the stage. | Read that timeline plus the current Runway filters. Rebind on filter or motion changes. |
| Photo shooting | `DioramaModeView.InitializeAsync` and `TerminateAsync` bound the view's lifetime. | Use its current filter model and loaded objects. Refresh bindings when the background changes. |
| 2D MV or rhythm gameplay | Check the separate 2D MV initialization path and the live setup's `isMVMode` flag. | Drop stale native references and unlocked rows on exit. Keep locks. |

1. Read `TimelineController.GetEffectMarkers()` and compare with the markers passed to `EffectPlayer.SetMarkers`. For clip effects, walk `GetTimelineAsset()`, its marker track, root tracks and child tracks. Record marker times, clip start/end, track bindings, and hierarchy mute state. A child director can require a separate conversion from local time to song time.
2. Resolve each track through its director's `GetGenericBinding`. Keep source identity distinct from the control target. The same `ef_Lv_110_shapes01` fires at 28.833 and 55.533 seconds. In `pioimp.playable`, two Laser cues share a name, time and index across camera tracks.
3. Read live status from the bound target after evaluation. A play marker supplies no end time. Recheck bindings after seeks, camera switches and character changes. Re-index a replaced asset and discard session references on exit. Keep live discovery for sources without timeline entries.

### Lighting bindings in the installed MVs

Matching the saved director bindings in `186_pioimp.unity` and `123_kaitov.unity` to track IDs in their playable assets gave the following results. These are file observations. Runtime rebinding still needs an in-game check.

| Track | Saved target and implication |
| --- | --- |
| Lighting and Rotation | Both scenes bind color/intensity and rotation to the Light and Transform on the same Directional Light object. KaitoV has three Lighting tracks targeting that one light. Keep one light row. |
| Character Lighting | A separate component on CharacterLighting or Character_Light holds rim settings. |
| Personal Light | All seven PioImp and ten KaitoV slots have empty saved bindings. Follow `PersonalLightTrack.UpdateBindObject(Character)` for the actual cast. |
| Animation and Activation | PioImp targets spotlight animators and laser GameObjects. Inspect their children before choosing a control. |
| Post-processing | PioImp binds Bloom, Paraffin, Soft Overlay and other tracks to the same Post-process Volume. Include the effect and source in the control identity. |

In Mellow's NormalCamera group, 220 personal clips target three character slots. The first two Lighting clips overlap from 1.833 to 3.167 seconds. The game exposes both Apply and Blend on its lighting mixers. A clip count or time range alone cannot give the final light value.

Share session and binding information across the panels. Keep the [scene scan and light controls](../src/tools/lightingRuntime.inl), [personal light hook](../src/tools/lighting.cpp) and [camera volume evaluation](../src/tools/postProcessingUrp.cpp). In a live check, compare bindings against those targets during the overlap, a camera change and a seek, then verify that unlocking restores the current game value.

## Shared session and panel controls

Keep the two windows independent. Give each a compact read-only line showing the detected mode, song or stage, active camera and MV time where available. Show only verified context. Both windows use the original MV clock even when the camera deliberately leads or trails a performer. Camera timing and Camera State stay in their own controls.

### Lighting

Keep the six columns, selection behavior, shared settings, individual overrides, copy/paste, reservations and Unlock all. Show the selected light's source below the table. A light driven by both Lighting and Rotation tracks stays in one row. Show scene lights even when no timeline binding is known.

Add individual color overrides under Personal light for confirmed on-stage positions alongside the existing all-character control. A position override takes priority over the shared value. Releasing it returns to the shared value if enabled, otherwise to the game. Refresh runtime bindings on cast changes and keep the overrides by stage position. Keep character shading, rim, shadow and ambient sections available. A stage beam controlled by an animator needs its own verified control before it can be presented as editable.

### Post-processing effects

Keep the three resizable columns and a compact category selector above the table. All lists contributing profile instances and verified standalone sources. In ordinary MVs expose particle, stage and canvas effects where identified. Photo Studio and Runway can add Color, Effect, Particle and Frame. Filters never promote a profile member to a standalone row.

Filtering changes the table only. Keep all locked cards visible below it with the source, current availability and a Release action. A row click toggles its lock without changing state. Only a locked checkbox changes on/off. If a locked source disappears, show that it is unavailable, keep the requested state and rebind only to the same source. Show on/off alone when no parameters are verified. Keep independent SoftOverlay controls, Paraffin's four fields and existing numeric edit behavior.

### Multi-component profiles in any mode

Offer a Profiles view whenever the displayed camera receives an identifiable profile contribution, including ordinary MVs. Keep the three-column table. Locking a profile opens one card with expandable component sections. Each section shows the source component's enabled flag, its supported fields and a Reset component action. Include disabled members inside the card so the user can inspect the full profile. Show only contributing or locked profiles.

Show a profile member only inside its owning profile card, even for a single-component profile. It has no separate table row or standalone lock. Reserve standalone rows for effects confirmed to have no profile owner. An unresolved owner or a final blended stack value does not qualify.

The profile switch temporarily mutes the whole source while preserving child edits. Component switches affect only that source. Opening a section changes nothing. Locking captures the profile's current supported values and override flags. Resetting one component removes only its edits. Releasing the profile clears the whole card's edits.

The small **Volume settings...** button follows the last component on a profile card. It starts collapsed and has no arrow. Show Weight (0–1) and Priority (signed numeric) for the owning volume. Opening or closing the section changes no values. Reset volume restores both native values without clearing component edits. Releasing the profile clears both volume and component edits. Standalone cards omit this section.

Apply the same ownership rule to every effect type. Distinguish repeated profile names by volume path or instance. Scope edits to the owning volume, profile and component before blending. Key standalone edits by their independent source. Preserve [Unity's volume priority and weighting](https://docs.unity3d.com/6000.0/Documentation/Manual/urp/volume-component-reference.html) and [per-parameter override rules](https://github.com/Unity-Technologies/Graphics/blob/master/Packages/com.unity.render-pipelines.core/Runtime/Volume/VolumeComponent.cs). Never offer a second editor for the final combined result.

For example, a profile containing Bloom, SoftOverlay and Vignette plus a verified independent Bloom produces two table rows. The first Bloom appears only in the profile card. The other has its own standalone card. Muting the profile or resetting its Bloom leaves the standalone settings intact. This example illustrates the UI and does not establish that the game supplies a standalone Bloom.

The cached `900_DressO_PP_Dream_A` and `900_DressO_Summer_PP_Dream_A` profiles reference the same four component types. Their serialized SoftOverlay weights are both 0.6 and their flare intensities are 3.2 and 7.0 respectively. These are authored settings. Actual contribution depends on native overrides, blending and renderer support.

| Dream_A member | Proposed controls |
| --- | --- |
| ScreenEdgeColor | Four corner colors with alpha. Blend mode requires an enum selector. |
| SoftOverlay | Weight, scaling weight, diffusion and downsample level. |
| ScreenSpaceLensFlare | Native intensity, tint, samples and other supported scalar fields. Warped scale and resolution need vector and enum controls. Verify Bloom texture availability. |
| ColorCurves | Component on/off. Editing the eight curves requires a separate keyframe editor and independent curve resources. |

The saved Post-process Volume in `186_pioimp.unity` (object 11014) references the eight-component `186_PioImp_PP`. In `123_kaitov.unity`, object 3987 references the seven-component `123_KaitoV_PP`. These are confirmed MV profiles. The sample does not establish that an ordinary MV selects Dream_A itself.

The [shared session manager](../src/tools/mvSession.cpp) polls the active scene while either panel or a post-processing lock needs it. It indexes bound output tracks and their clip intervals, reads effect markers from the scene controller and refreshes on seeks, camera changes and periodic rebinding. An “in clip” label describes the director's time within an authored interval. Live light and renderer state still determines what the panels display. Unbound child directors and camera-specific time conversion remain outside this index.

## First in-game check

Use an MV with an active profile containing Paraffin or Bloom. Verify that its unlocked checkbox does nothing. Lock the profile and edit a member in its card. Check that Weight and Priority start collapsed and affect only the owning volume. Mute and restore the profile, then release it across a cut. Verify that a second source of the same type keeps its own values. Repeat with another component type.
