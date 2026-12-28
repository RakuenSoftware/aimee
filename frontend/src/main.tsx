import { StrictMode } from 'react';
import { createRoot } from 'react-dom/client';
import { BrowserRouter } from 'react-router-dom';
import { ToastProvider } from '@rakuensoftware/smoothgui';
import '@rakuensoftware/smoothgui/styles';
import App from './App';
import { detectBasePath } from './api/client';

const basePath = detectBasePath();
if (basePath) {
  const origFetch = window.fetch.bind(window);
  window.fetch = (input: RequestInfo | URL, init?: RequestInit) => {
    if (typeof input === 'string' && (input.startsWith('/api/') || input.startsWith('/v1/') || input === '/logout')) {
      return origFetch(`${basePath}${input}`, init);
    }
    return origFetch(input, init);
  };
}

createRoot(document.getElementById('root')!).render(
  <StrictMode>
    <BrowserRouter basename={basePath || undefined}>
      <ToastProvider>
        <App basePath={basePath} />
      </ToastProvider>
    </BrowserRouter>
  </StrictMode>,
);
