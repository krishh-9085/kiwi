import { useState, useEffect, useRef } from 'react'
import { getPersonalityMeta } from '../../data/personalities'
import { PROVIDERS } from './providers'
import { INITIAL_FORM, mapConfigToForm, buildSavePayload } from './configAdapter'

export function useSettingsForm(config, onSaveConfig, onTriggerAction, onToast) {
  const [form, setForm] = useState(INITIAL_FORM)
  const [facts, setFacts] = useState([])
  const [pendingFollowUp, setPendingFollowUp] = useState('')
  const [savedWifis, setSavedWifis] = useState([])
  const [saving, setSaving] = useState(false)
  const [saved, setSaved] = useState(false)
  const [dirtyCount, setDirtyCount] = useState(0)

  const dirtyFieldsRef = useRef(new Set())
  const dirtyFactsRef = useRef(false)
  const customPromptDraftRef = useRef('')
  const savedTimerRef = useRef(null)

  useEffect(() => () => {
    if (savedTimerRef.current) clearTimeout(savedTimerRef.current)
  }, [])

  useEffect(() => {
    if (!config) return
    if (Array.isArray(config.wifi?.saved)) setSavedWifis(config.wifi.saved)
    const rawCustom = config.customPrompt ?? config.prompt ?? config.systemPrompt
    if (rawCustom && !dirtyFieldsRef.current.has('prompt')) {
      customPromptDraftRef.current = rawCustom
    }
    setForm((prev) => mapConfigToForm(config, prev, dirtyFieldsRef.current))
    if (!dirtyFactsRef.current && Array.isArray(config.memory?.facts)) {
      setFacts(config.memory.facts)
    }
    setPendingFollowUp(config.memory?.followUp || '')
  }, [config])

  const syncDirtyCount = () => {
    setDirtyCount(dirtyFieldsRef.current.size + (dirtyFactsRef.current ? 1 : 0))
  }

  const setField = (name, value) => {
    if (name === 'ww_model') {
      dirtyFieldsRef.current.delete('ww_cutoff')
    }
    dirtyFieldsRef.current.add(name)
    setForm((prev) => {
      const updated = { ...prev, [name]: value }
      if (name === 'ww_model') {
        const idx = Number(value)
        const cutoffs = Array.isArray(config?.wakeWord?.cutoffs) ? config.wakeWord.cutoffs : null
        if (cutoffs && cutoffs[idx] != null && Number.isFinite(Number(cutoffs[idx]))) {
          updated.ww_cutoff = Number(cutoffs[idx])
        } else if (Number(config?.wakeWord?.model) === idx && config?.wakeWord?.cutoff != null && Number.isFinite(Number(config.wakeWord.cutoff))) {
          updated.ww_cutoff = Number(config.wakeWord.cutoff)
        } else {
          updated.ww_cutoff = null
        }
      }
      if (name === 'prompt') {
        customPromptDraftRef.current = value
        updated.personality = 'custom'
        dirtyFieldsRef.current.add('personality')
      }
      if (name === 'llmprovider' && value === 'openrouter' && !prev.orurl) {
        updated.orurl = PROVIDERS.llm.openrouter.endpointFor()
        dirtyFieldsRef.current.add('orurl')
      }
      if (name === 'ttsprovider' && value === 'openrouter' && !prev.orttsurl) {
        updated.orttsurl = PROVIDERS.tts.openrouter.endpointFor()
        dirtyFieldsRef.current.add('orttsurl')
      }
      if (name === 'llmmodel' && (!prev.llmurl || prev.llmurl.includes('generativelanguage.googleapis.com'))) {
        updated.llmurl = PROVIDERS.llm.gemini.endpointFor(value)
        dirtyFieldsRef.current.add('llmurl')
      }
      if (name === 'geminittsmodel' && (!prev.geminittsurl || prev.geminittsurl.includes('generativelanguage.googleapis.com'))) {
        updated.geminittsurl = PROVIDERS.tts.gemini.endpointFor(value)
        dirtyFieldsRef.current.add('geminittsurl')
      }
      return updated
    })
    syncDirtyCount()
  }

  const handleChange = (e) => {
    const { name, value, type, checked } = e.target
    setField(name, type === 'checkbox' ? (checked ? '1' : '0') : value)
  }

  const markDirty = (name) => {
    dirtyFieldsRef.current.add(name)
    syncDirtyCount()
  }

  const clearDirty = (name) => {
    dirtyFieldsRef.current.delete(name)
    syncDirtyCount()
  }

  const selectPersonality = async (modeId) => {
    const meta = getPersonalityMeta(modeId)
    if (form.personality === 'custom' && form.prompt) {
      customPromptDraftRef.current = form.prompt
    }
    const nextPrompt = modeId === 'custom'
      ? (customPromptDraftRef.current || meta.prompt || form.prompt)
      : (meta.prompt || form.prompt)

    dirtyFieldsRef.current.add('personality')
    if (modeId === 'custom') dirtyFieldsRef.current.add('prompt')
    else dirtyFieldsRef.current.delete('prompt')

    setForm((prev) => ({ ...prev, personality: modeId, prompt: nextPrompt }))
    syncDirtyCount()

    if (onTriggerAction) {
      const res = await onTriggerAction(`/do?personality=${encodeURIComponent(modeId)}`)
      if (res && res.ok !== false) {
        dirtyFieldsRef.current.delete('personality')
        syncDirtyCount()
        onToast?.(`Personality set to ${meta.label}!`)
        return
      }
    }
    onToast?.(`Selected ${meta.label} — tap Save to apply`)
  }

  const discard = () => {
    dirtyFieldsRef.current.clear()
    dirtyFactsRef.current = false
    setDirtyCount(0)
    if (config) {
      setForm(mapConfigToForm(config, INITIAL_FORM, dirtyFieldsRef.current))
      if (Array.isArray(config.memory?.facts)) setFacts(config.memory.facts)
      setPendingFollowUp(config.memory?.followUp || '')
    }
    onToast?.('Unsaved changes discarded')
  }

  const save = async (e) => {
    if (e?.preventDefault) e.preventDefault()
    if (!config) {
      onToast?.('Device configuration not loaded yet — check connection and try again.')
      return
    }
    setSaving(true)
    const { payload, expectsReboot } = buildSavePayload({
      form,
      dirtyFields: dirtyFieldsRef.current,
      facts,
      dirtyFacts: dirtyFactsRef.current,
      config
    })
    try {
      dirtyFieldsRef.current.delete('ww_model')
      dirtyFieldsRef.current.delete('ww_cutoff')
      await onSaveConfig(payload, expectsReboot)
      dirtyFieldsRef.current.clear()
      dirtyFactsRef.current = false
      setDirtyCount(0)
      if (form.new_mem) setForm((prev) => ({ ...prev, new_mem: '' }))
      setSaved(true)
      onToast?.('Configuration saved & applied successfully!')
      if (savedTimerRef.current) clearTimeout(savedTimerRef.current)
      savedTimerRef.current = setTimeout(() => {
        setSaved(false)
        savedTimerRef.current = null
      }, 3000)
    } catch {
      onToast?.('Failed to save configuration. Check device connection.')
    } finally {
      setSaving(false)
    }
  }

  return {
    form,
    setForm,
    setField,
    handleChange,
    dirtyFieldsRef,
    markDirty,
    clearDirty,
    dirtyCount,
    isDirty: (name) => dirtyFieldsRef.current.has(name),
    facts,
    setFacts,
    dirtyFactsRef,
    pendingFollowUp,
    setPendingFollowUp,
    savedWifis,
    setSavedWifis,
    selectPersonality,
    saving,
    saved,
    save,
    discard
  }
}
