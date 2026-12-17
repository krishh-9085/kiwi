import React, { useState, useRef, useEffect } from 'react'
import { User, Plus, Trash2, X } from '../../Icons'
import { fieldLabelStyle, subPanelStyle, neutralBtnStyle } from '../fields'

export default function MemorySection({
  form,
  setForm,
  handleChange,
  markDirty,
  clearDirty,
  facts,
  setFacts,
  dirtyFactsRef,
  pendingFollowUp,
  setPendingFollowUp,
  onTriggerAction,
  onToast
}) {
  const [newFamName, setNewFamName] = useState('')
  const [newFamRel, setNewFamRel] = useState('')
  const [editingFamIdx, setEditingFamIdx] = useState(null)
  const [confirmClearMem, setConfirmClearMem] = useState(false)
  const clearMemTimerRef = useRef(null)

  useEffect(() => () => {
    if (clearMemTimerRef.current) clearTimeout(clearMemTimerRef.current)
  }, [])

  const familyMembers = String(form.mem_friends || '')
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean)

  const formatFamilyMember = (raw) => {
    const m = raw.match(/^(.+?)\s*\(([^)]+)\)\s*$/)
    return m ? { name: m[1].trim(), rel: m[2].trim(), raw } : { name: raw, rel: '', raw }
  }

  const resetFamilyDraft = () => {
    setEditingFamIdx(null)
    setNewFamName('')
    setNewFamRel('')
  }

  const handleEditFamily = (idx) => {
    if (editingFamIdx === idx) return resetFamilyDraft()
    const parsed = formatFamilyMember(familyMembers[idx] || '')
    setEditingFamIdx(idx)
    setNewFamName(parsed.name)
    setNewFamRel(parsed.rel)
  }

  const handleAddFamily = async () => {
    const name = newFamName.trim().replace(/,/g, '')
    const rel = newFamRel.trim().replace(/[(),]/g, '')
    if (!name) return
    const entry = rel ? `${name} (${rel})` : name
    const key = name.toLowerCase()
    const nextList = [...familyMembers]
    const existingIdx = (editingFamIdx !== null && editingFamIdx >= 0 && editingFamIdx < nextList.length)
      ? editingFamIdx
      : nextList.findIndex((item) => formatFamilyMember(item).name.toLowerCase() === key)

    if (existingIdx >= 0) nextList[existingIdx] = entry
    else nextList.push(entry)

    const updated = nextList.join(', ')
    if (onTriggerAction) {
      const res = await onTriggerAction('/do', { setfriends: updated })
      if (!res || res.ok === false) {
        onToast?.('Device offline — could not save family/friend.')
        return
      }
    }
    markDirty('mem_friends')
    setForm((prev) => ({ ...prev, mem_friends: updated }))
    resetFamilyDraft()
    onToast?.(existingIdx >= 0 ? 'Updated family/friend!' : 'Added to family & friends!')
  }

  const handleRemoveFamily = async (idx) => {
    const updated = familyMembers.filter((_, i) => i !== idx).join(', ')
    if (onTriggerAction) {
      const res = await onTriggerAction('/do', { setfriends: updated })
      if (!res || res.ok === false) {
        onToast?.('Device offline — could not remove member.')
        return
      }
    }
    markDirty('mem_friends')
    setForm((prev) => ({ ...prev, mem_friends: updated }))
    if (editingFamIdx !== null) resetFamilyDraft()
    onToast?.('Removed member!')
  }

  const handleAddFact = async () => {
    const txt = form.new_mem.trim()
    if (!txt) return
    const strippedNew = txt.replace(/^\[\d{1,2}\s+[A-Za-z]{3}\]\s*/, '').toLowerCase()
    if (facts.some((f) => f.replace(/^\[\d{1,2}\s+[A-Za-z]{3}\]\s*/, '').toLowerCase() === strippedNew)) {
      onToast?.('Already in memory!')
      return
    }
    if (onTriggerAction) {
      const res = await onTriggerAction('/do', { addmem: txt })
      if (!res || res.ok === false) {
        onToast?.('Device offline — fact not saved.')
        return
      }
    }
    dirtyFactsRef.current = true
    markDirty('new_mem')
    setFacts((prev) => [...prev, txt])
    setForm((prev) => ({ ...prev, new_mem: '' }))
    onToast?.('Fact saved to Kiwi memory!')
  }

  const handleDeleteFact = async (idx) => {
    if (onTriggerAction) {
      const res = await onTriggerAction('/do?delmem=' + idx)
      if (!res || res.ok === false) {
        onToast?.('Device offline — could not delete fact.')
        return
      }
    }
    dirtyFactsRef.current = true
    setFacts((prev) => prev.filter((_, i) => i !== idx))
    onToast?.('Fact removed!')
  }

  const handleClearFollowUp = async () => {
    if (onTriggerAction) {
      const res = await onTriggerAction('/do?clearfollowup=1')
      if (!res || res.ok === false) {
        onToast?.('Device offline — could not dismiss follow-up.')
        return
      }
    }
    setPendingFollowUp('')
    onToast?.('Follow-up dismissed!')
  }

  const handleClearAllMemory = async () => {
    if (!confirmClearMem) {
      setConfirmClearMem(true)
      if (clearMemTimerRef.current) clearTimeout(clearMemTimerRef.current)
      clearMemTimerRef.current = setTimeout(() => {
        setConfirmClearMem(false)
        clearMemTimerRef.current = null
      }, 4000)
      return
    }
    if (clearMemTimerRef.current) {
      clearTimeout(clearMemTimerRef.current)
      clearMemTimerRef.current = null
    }
    setConfirmClearMem(false)
    if (onTriggerAction) {
      const res = await onTriggerAction('/do?clearmem=1')
      if (!res || res.ok === false) {
        onToast?.('Device offline — memory was not cleared.')
        return
      }
    }
    resetFamilyDraft()
    clearDirty('mem_name')
    clearDirty('mem_friends')
    clearDirty('new_mem')
    dirtyFactsRef.current = false
    setForm((prev) => ({ ...prev, mem_name: '', mem_friends: '', new_mem: '' }))
    setFacts([])
    setPendingFollowUp('')
    onToast?.('All diary memories cleared!')
  }

  return (
    <div className="flux-white-card">
      <div className="flux-card-header u0 u5 u1 u7 u12">
        <span className="flux-card-title">
          <User size={16} />
          <span>Personal Life Diary &amp; Memory</span>
        </span>
        <button
          type="button"
          onClick={handleClearAllMemory}
          style={{
            display: 'inline-flex',
            alignItems: 'center',
            gap: '5px',
            padding: '5px 11px',
            borderRadius: '999px',
            fontSize: '11px',
            fontWeight: 700,
            cursor: 'pointer',
            background: confirmClearMem ? 'rgba(244, 63, 94, 0.14)' : 'var(--card-muted)',
            border: confirmClearMem ? '1px solid #F43F5E' : '1px solid var(--border-light)',
            color: confirmClearMem ? '#F43F5E' : 'var(--text-muted)'
          }}
        >
          <Trash2 size={12} />
          <span>{confirmClearMem ? 'Confirm Clear?' : 'Clear Memory'}</span>
        </button>
      </div>

      {pendingFollowUp && (
        <div className="u48 u118 u61 u34 u6 u0 u5 u1 u45">
          <div className="u11 u4">
            <span className="u3 u2 u119">Next Check-In:</span>
            <span>{pendingFollowUp}</span>
          </div>
          <button
            type="button"
            className="flux-hit-btn u9 u16 u0"
            onClick={handleClearFollowUp}
            aria-label="Dismiss follow-up"
            style={{ background: 'transparent', border: 'none', color: '#F43F5E', padding: '2px 4px' }}
          >
            <X size={14} />
          </button>
        </div>
      )}

      <div className="u48">
        <label htmlFor="cfg-mem-name" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Your Name (Owner)</label>
        <input
          id="cfg-mem-name"
          type="text"
          name="mem_name"
          maxLength={40}
          value={form.mem_name}
          onChange={handleChange}
          placeholder="Enter your name (e.g. Rohil)"
          className="flux-field-input"
        />
      </div>

      <div className="u48">
        <label htmlFor="cfg-mem-friends" style={{ ...fieldLabelStyle, fontWeight: 600 }}>
          Friends &amp; Family Members ({familyMembers.length})
        </label>
        {familyMembers.length > 0 ? (
          <div className="u0 u12 u8 u47">
            {familyMembers.map((member, idx) => {
              const { name, rel } = formatFamilyMember(member)
              const relParts = rel ? rel.split(/\s*(?:\|| - )\s*/).filter(Boolean) : []
              const baseRel = relParts[0] || ''
              const linkNote = relParts.slice(1).join(' · ')
              const isEditing = editingFamIdx === idx
              return (
                <span
                  key={`${member}#${idx}`}
                  style={{
                    display: 'inline-flex',
                    alignItems: 'center',
                    gap: '4px',
                    padding: '4px 8px 4px 12px',
                    borderRadius: '999px',
                    fontSize: '12px',
                    background: isEditing ? 'var(--card-muted)' : 'var(--card-subtle)',
                    border: isEditing ? '1px solid var(--border-dark)' : '1px solid var(--border-light)',
                    color: 'var(--text-dark)'
                  }}
                >
                  <button
                    type="button"
                    onClick={() => handleEditFamily(idx)}
                    aria-label={`Edit ${name}`}
                    className="u14 u1 u28 u12 u29 u26 u44 u9"
                    style={{ color: 'inherit', fontSize: 'inherit', textAlign: 'left' }}
                  >
                    <span className="u13">{name}</span>
                    {baseRel && <span className="u2 u18">({baseRel})</span>}
                    {linkNote && <span className="u2 u19 u13">· {linkNote}</span>}
                  </button>
                  <button
                    type="button"
                    className="flux-hit-btn u9 u81 u0 u1 u33"
                    onClick={() => handleRemoveFamily(idx)}
                    aria-label={`Remove ${name}`}
                    style={{ background: 'transparent', border: 'none', color: '#F43F5E' }}
                  >
                    <X size={13} />
                  </button>
                </span>
              )
            })}
          </div>
        ) : (
          <div className="u2 u11 u38">No family/friends added yet — add below or tell Kiwi in voice!</div>
        )}

        <div className="u0 u7 u12 u38">
          <input
            type="text"
            aria-label="Family member name"
            maxLength={40}
            value={newFamName}
            onChange={(e) => setNewFamName(e.target.value)}
            onKeyDown={(e) => { if (e.key === 'Enter') { e.preventDefault(); handleAddFamily() } }}
            placeholder="Name (e.g. Yunay)"
            className="flux-field-input u10 u120 u11"
            style={{ flex: '1 1 120px' }}
          />
          <input
            type="text"
            aria-label="Family member relation"
            maxLength={40}
            value={newFamRel}
            onChange={(e) => setNewFamRel(e.target.value)}
            onKeyDown={(e) => { if (e.key === 'Enter') { e.preventDefault(); handleAddFamily() } }}
            placeholder="Relation (e.g. Bhatija)"
            className="flux-field-input u121 u10 u120 u11"
          />
          <button type="button" onClick={handleAddFamily} className="flux-btn" style={{ ...neutralBtnStyle, padding: '0 16px', minHeight: '44px' }}>
            <Plus size={14} />
            <span>{editingFamIdx !== null ? 'Update' : 'Add'}</span>
          </button>
        </div>

        <input
          id="cfg-mem-friends"
          type="text"
          name="mem_friends"
          maxLength={300}
          value={form.mem_friends}
          onChange={(e) => {
            if (editingFamIdx !== null) setEditingFamIdx(null)
            handleChange(e)
          }}
          placeholder="Comma-separated: Rohan (best friend), Priya (sister), Papa"
          className="flux-field-input u11"
          style={{ color: 'var(--text-muted)' }}
        />
      </div>

      <div className="u48">
        <div style={{ ...fieldLabelStyle, fontWeight: 600 }}>Facts Kiwi Remembers About You ({facts.length}/16)</div>
        <div style={{ ...subPanelStyle, padding: '10px 14px', maxHeight: '190px', overflowY: 'auto', display: 'flex', flexDirection: 'column', gap: '4px' }}>
          {facts.length === 0 ? (
            <div className="u2 u11" style={{ padding: '6px 0' }}>No memory facts stored yet.</div>
          ) : (
            facts.map((fact, idx) => {
              const dm = String(fact).match(/^(\[\d{1,2}\s+[A-Za-z]{3}\])\s*(.+)$/)
              return (
                <div key={`${fact}#${idx}`} className="u0 u5 u1 u7 u11 u4">
                  <span>
                    {dm ? (<><span className="u19 u3 u2 u119">{dm[1]}</span><span>{dm[2]}</span></>) : <>• {fact}</>}
                  </span>
                  <button
                    type="button"
                    aria-label={`Delete memory fact: ${fact}`}
                    onClick={() => handleDeleteFact(idx)}
                    className="u29 u26 u91 u9 u88 u60 u44 u16 u0 u1 u33"
                  >
                    <X size={14} />
                  </button>
                </div>
              )
            })
          )}
        </div>
      </div>

      <div>
        <label htmlFor="cfg-new-mem" style={{ ...fieldLabelStyle, marginBottom: '4px', fontWeight: 600 }}>Add New Memory Fact / Event</label>
        <div className="u0 u7">
          <input
            id="cfg-new-mem"
            type="text"
            name="new_mem"
            maxLength={120}
            value={form.new_mem}
            onChange={handleChange}
            onKeyDown={(e) => { if (e.key === 'Enter') { e.preventDefault(); handleAddFact() } }}
            placeholder="e.g. Coding test tomorrow / Loves chai"
            className="flux-field-input u31 u10"
          />
          <button type="button" onClick={handleAddFact} className="flux-btn" style={{ ...neutralBtnStyle, padding: '0 16px', minHeight: '44px' }}>
            <Plus size={14} />
            <span>Add Fact</span>
          </button>
        </div>
      </div>
    </div>
  )
}
