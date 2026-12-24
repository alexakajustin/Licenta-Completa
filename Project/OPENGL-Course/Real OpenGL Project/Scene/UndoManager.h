#pragma once

#include <vector>
#include <memory>
#include <string>
#include <cstdio>
#include <cstdint>

// =====================================================================
// UndoAction — Abstract base for all undoable operations
// =====================================================================
class UndoAction
{
public:
	virtual ~UndoAction() = default;
	virtual void Undo() = 0;
	virtual void Redo() = 0;
	virtual std::string GetDescription() const = 0;
	virtual bool ChangesScene() const { return true; }	// False: nothing the scene file holds
	uint64_t id = 0;	// Given by the UndoManager
};

// =====================================================================
// UndoManager — Manages undo/redo stacks using the Command Pattern
// =====================================================================
class UndoManager
{
public:
	UndoManager() = default;
	~UndoManager() = default;

	// Execute an action (it has already been performed), push to undo stack
	void PushAction(std::unique_ptr<UndoAction> action)
	{
		// Adding a new action invalidates the redo history
		redoStack.clear();

		action->id = ++lastId;
		revision++;
		undoStack.push_back(std::move(action));
		printf("[UndoManager] Pushed: %s (Stack: %d)\n",
			undoStack.back()->GetDescription().c_str(), (int)undoStack.size());

		// Enforce max stack size
		while ((int)undoStack.size() > maxStackSize) {
			if (undoStack.front()->ChangesScene()) forgotten = undoStack.front()->id;
			undoStack.erase(undoStack.begin());
		}
	}

	void Undo()
	{
		if (undoStack.empty()) return;

		auto action = std::move(undoStack.back());
		undoStack.pop_back();

		printf("[UndoManager] Undo: %s\n", action->GetDescription().c_str());
		action->Undo();

		redoStack.push_back(std::move(action));
	}

	void Redo()
	{
		if (redoStack.empty()) return;

		auto action = std::move(redoStack.back());
		redoStack.pop_back();

		printf("[UndoManager] Redo: %s\n", action->GetDescription().c_str());
		action->Redo();

		undoStack.push_back(std::move(action));
	}

	bool CanUndo() const { return !undoStack.empty(); }
	bool CanRedo() const { return !redoStack.empty(); }

	void Clear()
	{
		undoStack.clear();
		redoStack.clear();
		forgotten = 0;
		MarkSaved();
	}

	// Whether the scene differs from its file: undoing back to the saved state makes it clean again
	bool IsDirty() const { return touched || LastSceneEdit() != saved; }
	void MarkSaved() { touched = false; saved = LastSceneEdit(); }
	uint64_t Revision() const { return revision; }	// Another number after every change
	void MarkDirty() { touched = true; revision++; }	// A change that has no undo step (a graph ran)

	int GetUndoCount() const { return (int)undoStack.size(); }
	int GetRedoCount() const { return (int)redoStack.size(); }

	std::string GetUndoDescription() const {
		return undoStack.empty() ? "" : undoStack.back()->GetDescription();
	}
	std::string GetRedoDescription() const {
		return redoStack.empty() ? "" : redoStack.back()->GetDescription();
	}

private:
	uint64_t LastSceneEdit() const
	{
		for (auto it = undoStack.rbegin(); it != undoStack.rend(); ++it) if ((*it)->ChangesScene()) return (*it)->id;
		return forgotten;
	}
	uint64_t revision = 1, lastId = 0, saved = 0, forgotten = 0;
	bool touched = false;
	std::vector<std::unique_ptr<UndoAction>> undoStack;
	std::vector<std::unique_ptr<UndoAction>> redoStack;
	int maxStackSize = 100;
};
