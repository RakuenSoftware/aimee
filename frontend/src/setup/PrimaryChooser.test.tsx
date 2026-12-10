/** @vitest-environment jsdom */
import {cleanup, fireEvent, render, screen, waitFor} from '@testing-library/react';
import {afterEach, describe, expect, it, vi} from 'vitest';
import PrimaryChooser from './PrimaryChooser';
vi.mock('@rakuensoftware/smoothgui', () => ({
  Button: ({children, variant: _variant, ...props}: Record<string, unknown>) => <button {...props}>{children as never}</button>,
}));
afterEach(() => {cleanup(); vi.unstubAllGlobals();});
describe('local primary model', () => {
  it('registers a local OpenAI-compatible model without inventing an API key', async () => {
    const configured = vi.fn();
    const fetch = vi.fn().mockResolvedValue({status:200, json:async () => ({status:'ok'})});
    vi.stubGlobal('fetch', fetch);
    render(<PrimaryChooser onConfigured={configured} />);
    fireEvent.click(screen.getByRole('button', {name:/OpenAI-compatible or local/}));
    fireEvent.change(screen.getByLabelText('Endpoint'), {target:{value:'https://aimee-llm:8761'}});
    fireEvent.change(screen.getByLabelText('Model'), {target:{value:'local-served-model'}});
    fireEvent.click(screen.getByRole('button', {name:'Save & set as primary'}));
    await waitFor(() => expect(configured).toHaveBeenCalledWith('openai'));
    const body = JSON.parse(fetch.mock.calls[0][1].body);
    expect(body.args).toContain('https://aimee-llm:8761');
    expect(body.args).toContain('--default');
    expect(body.args).not.toContain('--key');
  });
  it('still requires a credential for the Anthropic API', () => {
    const fetch = vi.fn(); vi.stubGlobal('fetch',fetch);
    render(<PrimaryChooser onConfigured={vi.fn()} />);
    fireEvent.click(screen.getByRole('button', {name:/Anthropic API/}));
    fireEvent.click(screen.getByRole('button', {name:'Save & set as primary'}));
    expect(screen.getByText('Endpoint, model, and API key are all required.')).toBeTruthy();
    expect(fetch).not.toHaveBeenCalled();
  });
  it('offers Gemini Subscription OAuth without asking for an API key', async () => {
    const configured = vi.fn();
    const fetch = vi.fn(async (url: string) => {
      if (url === '/api/models/oauth/start') return {status:200, json:async () => ({session:'g1', url:'https://accounts.google.com/o/oauth2/auth', needs_code_back:true})};
      if (url === '/api/models/oauth/code') return {status:200, json:async () => ({status:'ok'})};
      if (url === '/api/models/oauth/poll') return {status:200, json:async () => ({state:'authenticated', agent:'gemini'})};
      return {status:200, json:async () => ({status:'ok'})};
    });
    vi.stubGlobal('fetch', fetch);
    render(<PrimaryChooser onConfigured={configured} />);
    fireEvent.click(screen.getByRole('button', {name:/Gemini Subscription/}));
    expect(screen.queryByLabelText(/API key/i)).toBeNull();
    fireEvent.click(screen.getByRole('button', {name:/Sign in with Gemini Subscription/}));
    await screen.findByText('https://accounts.google.com/o/oauth2/auth');
    fireEvent.change(screen.getByPlaceholderText('paste code'), {target:{value:'g-code'}});
    fireEvent.click(screen.getByRole('button', {name:'Submit code'}));
    await waitFor(() => expect(configured).toHaveBeenCalledWith('gemini'));
  });
});
