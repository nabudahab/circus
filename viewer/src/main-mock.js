// Entry point of the mock page: the viewer over the mock bundle, with the mock
// session standing in for the WebAssembly engine. Any file opened or dropped
// plays the mock's fixed run.

import { start } from './app.js';
import { MockSession } from '../mock/session.js';

start(MockSession);
