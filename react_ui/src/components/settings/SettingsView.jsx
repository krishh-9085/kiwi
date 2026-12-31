import React, { useState } from 'react'
import { Save, RefreshCw, CheckCircle2 } from '../Icons'
import { Tooltip } from '../Tooltip'
import { useSettingsForm } from './useSettingsForm'
import { neutralBtnStyle } from './fields'
import WifiSection from './sections/WifiSection'
import AiModelsSection from './sections/AiModelsSection'
import DeviceSection from './sections/DeviceSection'
import PersonalitySection from './sections/PersonalitySection'
import IntegrationsSection from './sections/IntegrationsSection'
import MemorySection from './sections/MemorySection'
import AdvancedSection from './sections/AdvancedSection'

const SETTING_TABS = [
  { id: 'basic', lbl: 'Basic' },
  { id: 'device', lbl: 'Device' },
  { id: 'integrations', lbl: 'Integrations' },
  { id: 'memory', lbl: 'Memory' },
  { id: 'advanced', lbl: 'Advanced' }
]

export default function SettingsView({
  config,
  onSaveConfig,
  onTriggerAction,
  onToast,
  getBaseUrl
}) {
  const [activeTab, setActiveTab] = useState('basic')
  const {
    form,
    setForm,
    setField,
    handleChange,
    markDirty,
    clearDirty,
    dirtyCount,
    isDirty,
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
  } = useSettingsForm(config, onSaveConfig, onTriggerAction, onToast)

  return (
    <form onSubmit={save} className="u0 u15 u89">
      {/* Category Navigation Tabs */}
      <div className="u0 u15 u36">
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            gap: '6px',
            flexWrap: 'nowrap',
            overflowX: 'auto',
            scrollbarWidth: 'none',
            paddingBottom: '2px'
          }}
        >
          {SETTING_TABS.map((tab) => {
            const active = activeTab === tab.id
            return (
              <button
                key={tab.id}
                type="button"
                onClick={() => setActiveTab(tab.id)}
                className="flux-btn"
                style={{
                  padding: '7px 12px',
                  fontSize: '12px',
                  borderRadius: '999px',
                  whiteSpace: 'nowrap',
                  flex: '1 0 auto',
                  justifyContent: 'center',
                  fontWeight: active ? 700 : 600,
                  background: active ? 'var(--card-muted)' : 'var(--card-white)',
                  color: active ? 'var(--text-dark)' : 'var(--text-muted)',
                  border: active ? '1px solid var(--border-dark)' : '1px solid var(--border-light)',
                  boxShadow: active ? 'none' : '0 2px 6px rgba(0, 0, 0, 0.03)',
                  transition: 'all 0.14s ease'
                }}
              >
                {tab.lbl}
              </button>
            )
          })}
        </div>
      </div>

      {activeTab === 'basic' && (
        <>
          <WifiSection
            form={form}
            setField={setField}
            handleChange={handleChange}
            savedWifis={savedWifis}
            setSavedWifis={setSavedWifis}
            config={config}
            getBaseUrl={getBaseUrl}
            onToast={onToast}
          />
          <AiModelsSection
            form={form}
            setField={setField}
            handleChange={handleChange}
            isDirty={isDirty}
            clearDirty={clearDirty}
            onTriggerAction={onTriggerAction}
            onToast={onToast}
          />
          <PersonalitySection
            form={form}
            handleChange={handleChange}
            onSelectPersonality={selectPersonality}
          />
        </>
      )}

      {activeTab === 'device' && (
        <DeviceSection form={form} setField={setField} handleChange={handleChange} />
      )}

      {activeTab === 'integrations' && (
        <IntegrationsSection
          form={form}
          setField={setField}
          handleChange={handleChange}
          isDirty={isDirty}
          config={config}
          onTriggerAction={onTriggerAction}
          onToast={onToast}
        />
      )}

      {activeTab === 'memory' && (
        <MemorySection
          form={form}
          setForm={setForm}
          handleChange={handleChange}
          markDirty={markDirty}
          clearDirty={clearDirty}
          facts={facts}
          setFacts={setFacts}
          dirtyFactsRef={dirtyFactsRef}
          pendingFollowUp={pendingFollowUp}
          setPendingFollowUp={setPendingFollowUp}
          onTriggerAction={onTriggerAction}
          onToast={onToast}
        />
      )}

      {activeTab === 'advanced' && (
        <AdvancedSection
          form={form}
          setField={setField}
          handleChange={handleChange}
          isDirty={isDirty}
        />
      )}

      {/* Save Bar (sticky at bottom so mobile AP setup never forces scrolling past all sections) */}
      <div
        className="u77"
        style={{
          position: 'sticky',
          bottom: 0,
          zIndex: 25,
          padding: '12px 10px calc(14px + env(safe-area-inset-bottom, 0px))',
          background: 'linear-gradient(to top, var(--app-bg) 78%, transparent)',
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'center',
          gap: '12px',
          flexWrap: 'wrap'
        }}
        onPointerDown={() => {
          const el = document.activeElement
          if (el && (el.tagName === 'INPUT' || el.tagName === 'TEXTAREA')) {
            el.blur()
          }
        }}
      >
        {dirtyCount > 0 && !saving && (
          <button
            type="button"
            onClick={discard}
            className="flux-btn"
            style={{ ...neutralBtnStyle, padding: '12px 20px', fontSize: '13px', fontWeight: 700 }}
          >
            Discard ({dirtyCount})
          </button>
        )}

        <Tooltip title={saved ? 'Settings Saved!' : (saving ? 'Saving...' : 'Save Configuration & Apply')} placement="top">
          <button
            type="submit"
            disabled={saving}
            className={`flux-save-btn ${saved ? 'is-success' : ''}`}
            style={{ padding: '14px 42px', fontSize: '15px' }}
          >
            {saved ? (
              <>
                <CheckCircle2 size={18} />
                <span>Configuration Saved &amp; Applied!</span>
              </>
            ) : saving ? (
              <>
                <RefreshCw size={18} className="spin-fast" />
                <span>Saving Configuration...</span>
              </>
            ) : (
              <>
                <Save size={18} />
                <span>{dirtyCount > 0 ? `Save ${dirtyCount} Change${dirtyCount > 1 ? 's' : ''}` : 'Save Configuration & Apply'}</span>
              </>
            )}
          </button>
        </Tooltip>
      </div>
    </form>
  )
}
