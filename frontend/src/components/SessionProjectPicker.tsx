import ProjectPicker, { type ProjectSelection } from './ProjectPicker';
import { useSessions } from '../SessionContext';

/**
 * ProjectPicker bound to the active session's `projectRoot`/`projectName`.
 * Shared by Chat, Editor, EditWorkflows, and Graph so every tab updates the
 * same active-session workspace binding.
 */
export default function SessionProjectPicker() {
  const { active, patchSession } = useSessions();
  return (
    <ProjectPicker
      key={active?.id ?? 'none'}
      value={active?.projectRoot ?? ''}
      onChange={(sel: ProjectSelection | null) => {
        if (!active) return;
        const projectRoot = sel ? `${sel.root}/${sel.project}` : '';
        patchSession(active.id, { projectRoot, projectName: sel?.project ?? '' });
      }}
    />
  );
}
