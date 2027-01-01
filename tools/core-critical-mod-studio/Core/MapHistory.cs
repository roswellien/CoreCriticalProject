using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// One reversible edit to a JSON node tree. Nodes are held by reference: a JsonNode has at most
/// one parent, so the stored Before/After/Item nodes are detached instances that Apply and
/// Revert re-attach. A container value keeps the same instance through undo and redo, so later
/// history entries that refer to children of it stay valid; nothing here clones.
/// </summary>
internal abstract record MapChange
{
    public abstract void Apply();

    public abstract void Revert();
}

/// <summary>Sets one object member, or removes the key when HasAfter is false.</summary>
internal sealed record SetField(
    JsonObject Owner,
    string Key,
    bool HadBefore,
    JsonNode? Before,
    bool HasAfter,
    JsonNode? After) : MapChange
{
    public override void Apply()
    {
        // Assigning the indexer detaches the node the key held before, which is exactly the
        // Before instance this change keeps, so containers survive undo/redo by reference.
        if (HasAfter)
        {
            if (After!.Parent is not null)
                throw new InvalidOperationException(
                    "The replacement value still has a JSON parent; detach it first.");
            Owner[Key] = After;
        }
        else
        {
            Owner.Remove(Key);
        }
    }

    public override void Revert()
    {
        if (HadBefore)
        {
            // A JSON null is a null reference here, and it is a value of its own.
            if (Before?.Parent is not null)
                throw new InvalidOperationException(
                    "The restored value still has a JSON parent; detach it first.");
            Owner[Key] = Before;
        }
        else
        {
            Owner.Remove(Key);
        }
    }
}

/// <summary>Inserts or removes one array item at the captured index.</summary>
internal sealed record ListChange(JsonArray Array, int Index, JsonObject Item, bool Inserted)
    : MapChange
{
    public override void Apply()
    {
        if (Inserted)
        {
            if (Item.Parent is not null)
                throw new InvalidOperationException("The inserted item still has a JSON parent.");
            Array.Insert(Index, Item);
        }
        else
        {
            if (Index < 0 || Index >= Array.Count || !ReferenceEquals(Array[Index], Item))
                throw new InvalidOperationException(
                    "The array no longer holds the removed item at the captured index.");
            Array.RemoveAt(Index);
        }
    }

    public override void Revert()
    {
        if (Inserted)
            Array.RemoveAt(Index);
        else
            Array.Insert(Index, Item);
    }
}

/// <summary>
/// Undo and redo over MapChange steps. Consecutive steps that share a non-null merge key join
/// into one step, so a drag or a text field becomes a single undo; BreakMerge, Undo and Redo
/// end the joining. At most <see cref="MaxSteps"/> steps are kept and the oldest are dropped.
/// </summary>
public sealed class MapHistory
{
    public const int MaxSteps = 200;

    private sealed record Step(string Label, List<MapChange> Changes);

    private readonly List<Step> undoSteps = new();
    private readonly List<Step> redoSteps = new();
    private string? openMergeKey;

    public event Action? Changed;

    public bool CanUndo => undoSteps.Count > 0;

    public bool CanRedo => redoSteps.Count > 0;

    public string? UndoLabel => undoSteps.Count > 0 ? undoSteps[^1].Label : null;

    public string? RedoLabel => redoSteps.Count > 0 ? redoSteps[^1].Label : null;

    /// <summary>
    /// Runs the changes as one step. When one of them throws, the changes already applied are
    /// reverted and the error is rethrown, so the document is exactly as before the call. A step
    /// whose changes change nothing is not recorded.
    /// </summary>
    internal void Apply(string label, IReadOnlyList<MapChange> changes, string? mergeKey = null)
    {
        ArgumentNullException.ThrowIfNull(label);
        ArgumentNullException.ThrowIfNull(changes);
        var effective = new List<MapChange>(changes.Count);
        foreach (var change in changes)
            if (!IsNoOp(change))
                effective.Add(change);

        int applied = 0;
        try
        {
            foreach (var change in effective)
            {
                change.Apply();
                applied++;
            }
        }
        catch
        {
            for (int i = applied - 1; i >= 0; i--)
                effective[i].Revert();
            throw;
        }

        if (effective.Count == 0)
            return;

        if (mergeKey is not null && openMergeKey == mergeKey && undoSteps.Count > 0)
        {
            var last = undoSteps[^1];
            foreach (var change in effective)
            {
                var setField = change as SetField;
                int existingIndex = -1;
                if (setField is not null)
                {
                    for (int i = 0; i < last.Changes.Count; i++)
                    {
                        if (last.Changes[i] is SetField existing
                            && ReferenceEquals(existing.Owner, setField.Owner)
                            && existing.Key == setField.Key)
                        {
                            existingIndex = i;
                            break;
                        }
                    }
                }
                if (existingIndex >= 0 && setField is not null)
                {
                    // Join per member: the first Before stays, the last After wins.
                    var existing = (SetField)last.Changes[existingIndex];
                    last.Changes[existingIndex] = existing with
                    {
                        HasAfter = setField.HasAfter,
                        After = setField.After
                    };
                }
                else
                {
                    last.Changes.Add(change);
                }
            }
            last.Changes.RemoveAll(IsBackToStart);
            if (last.Changes.Count == 0)
            {
                undoSteps.RemoveAt(undoSteps.Count - 1);
                // The next edit must not join the step before this one.
                openMergeKey = null;
            }
        }
        else
        {
            undoSteps.Add(new Step(label, effective));
            redoSteps.Clear();
            while (undoSteps.Count > MaxSteps)
                undoSteps.RemoveAt(0);
            openMergeKey = mergeKey;
        }
        Changed?.Invoke();
    }

    public void Undo()
    {
        if (undoSteps.Count == 0)
            throw new InvalidOperationException("Nothing to undo.");
        var step = undoSteps[^1];
        // A step that can't be reverted stays where it is.
        RevertAll(step);
        undoSteps.RemoveAt(undoSteps.Count - 1);
        redoSteps.Add(step);
        openMergeKey = null;
        Changed?.Invoke();
    }

    public void Redo()
    {
        if (redoSteps.Count == 0)
            throw new InvalidOperationException("Nothing to redo.");
        var step = redoSteps[^1];
        int applied = 0;
        try
        {
            foreach (var change in step.Changes)
            {
                change.Apply();
                applied++;
            }
        }
        catch
        {
            for (int i = applied - 1; i >= 0; i--)
                step.Changes[i].Revert();
            throw;
        }
        redoSteps.RemoveAt(redoSteps.Count - 1);
        undoSteps.Add(step);
        openMergeKey = null;
        Changed?.Invoke();
    }

    /// <summary>Ends merge joining; called when a drag or a text field ends.</summary>
    public void BreakMerge() => openMergeKey = null;

    public void Clear()
    {
        undoSteps.Clear();
        redoSteps.Clear();
        openMergeKey = null;
        Changed?.Invoke();
    }

    private static void RevertAll(Step step)
    {
        int reverted = 0;
        try
        {
            for (int i = step.Changes.Count - 1; i >= 0; i--)
            {
                step.Changes[i].Revert();
                reverted++;
            }
        }
        catch
        {
            // Put back what was already reverted so the document is exactly as before the Undo.
            for (int i = step.Changes.Count - reverted; i < step.Changes.Count; i++)
                step.Changes[i].Apply();
            throw;
        }
    }

    // Only for plain values: later steps can refer to the nodes inside a container.
    private static bool IsBackToStart(MapChange change) => change is SetField field
        && field.HadBefore == field.HasAfter && field.Before is (null or JsonValue)
        && field.After is (null or JsonValue) && JsonNode.DeepEquals(field.Before, field.After);

    private static bool IsNoOp(MapChange change) => change is SetField setField && IsNoOp(setField);

    private static bool IsNoOp(SetField setField)
    {
        bool hasNow = setField.Owner.TryGetPropertyValue(setField.Key, out var now);
        if (hasNow != setField.HadBefore)
            return false;
        if (!setField.HasAfter)
            return !hasNow;
        return hasNow && JsonNode.DeepEquals(now, setField.After);
    }
}
