// What both parts of the page need: elements, and talking to the machine.

export class NotSignedInError extends Error {}

// `content` is a text, an element, or a list of them.
export function element(name, attributes = {}, content = []) {
    const made = document.createElement(name);
    for (const [key, value] of Object.entries(attributes)) made.setAttribute(key, value);
    made.append(...(Array.isArray(content) ? content : [content]));
    return made;
}

async function ask(path, options) {
    let response;
    try {
        response = await fetch(path, options);
    } catch {
        throw new Error("No answer from this machine.");
    }
    const answer = await response.json();
    if (response.status === 401) throw new NotSignedInError(answer.error);
    if (!response.ok) throw new Error(answer.error);
    return answer;
}

export function get(path) {
    return ask(path, {});
}

export function post(path, body) {
    return ask(path, {
        method: "POST",
        headers: { "Content-Type": "application/json", "X-MW3-Control": "1" },
        body: JSON.stringify(body),
    });
}
