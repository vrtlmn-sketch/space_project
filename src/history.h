#pragma once
// Undo and redo for everything that changes the scene or its settings.
//
// No edit reports itself. The scene is described twice round every piece of
// interaction, once just before a click or key acts and once after the last
// control is let go, and what differs is the step. So a new slider needs
// nothing here: if it is in the project file, it can be undone.
//
// Steps form a tree: an edit made after going back starts a new branch and the
// old one stays. Deleted bodies and clouds are kept whole, so getting one back
// is getting that one back and not a copy of it.
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "cloudObject.h"
#include "lineObject.h"
#include "physicsObject.h"
#include "projectSerializer.h"
#include "renderer.h"

class EditHistory {
public:
  EditHistory(Renderer& renderer, std::vector<PhysicsObject>& objects, std::vector<LineObject>& lines,
              std::vector<std::unique_ptr<CloudObject>>& clouds, GridData& grid,
              std::vector<UniverseRecord>& records, std::vector<UniBodyEdit>& bodyEdits);
  ~EditHistory();

  // Set by main(): how the settings are read from and written to the renderer
  // (without its camera), the grid rebuilt, the recorded frames dropped, and
  // what hangs off the universe records emptied after they have changed.
  std::function<SceneSettings()>            readSettings;
  std::function<void(const SceneSettings&)> writeSettings;
  std::function<void(const GridData&)>      writeGrid;
  std::function<void()>                     clearSimulation;
  std::function<void()>                     recordsChanged;

  void BeginFrame();                         // right after Renderer::BeginFrame, before anything acts on input
  void Draw();                               // the panel and the note after an undo
  void Reset(const std::string& label);      // another project: nothing before it can be gone back to

  // Whoever takes something out of the scene hands it over here.
  void Bury(std::unique_ptr<CloudObject> c);
  void Bury(PhysicsObject&& o);

  bool CanUndo() const;
  bool CanRedo() const;
  std::string UndoLabel() const;
  std::string RedoLabel() const;
  void Undo() { --wantSteps; }
  void Redo() { ++wantSteps; }
  void TogglePanel() { panelOpen = !panelOpen; panelFocus = panelOpen; }

private:
  struct Impl;
  std::unique_ptr<Impl> im;
  int  wantSteps{0};
  int  wantNode{-1};
  bool panelOpen{false}, panelFocus{false};
};
