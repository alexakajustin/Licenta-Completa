#include "Core/Window.h"

Window::Window()
{
	width = 800;
	height = 600;
	xChange = 0.0f;
	yChange = 0.0f;
	yScrollChange = 0.0f;
	for (size_t i = 0; i < 1024; i++)
	{
		keys[i] = 0;
	}
	for (size_t i = 0; i < 32; i++)
	{
		mouseButtons[i] = 0;
	}
}

Window::Window(GLfloat windowWidth, GLfloat windowHeight)/* : Window()*/
{
	width = (GLint)windowWidth;
	height = (GLint)windowHeight;
	xChange = 0.0f;
	yChange = 0.0f;
	yScrollChange = 0.0f;
	for (size_t i = 0; i < 1024; i++)
	{
		keys[i] = 0;
	}
	for (size_t i = 0; i < 32; i++)
	{
		mouseButtons[i] = 0;
	}
}

Window::~Window()
{
	glfwDestroyWindow(mainWindow);
	glfwTerminate();
}

int Window::Initialise()
{
	// initialise GLFW
	if (!glfwInit())
	{
		printf("GLFW INIT FAILED!");
		glfwTerminate();
		return 1;
	}

	// set up GLFW window properties
	glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
	// stop backwards compatibility to assure no deprecation
	glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
	// forward compatible
	glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#ifdef _DEBUG
	glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GL_TRUE); // Every call checked and reported (slow)
#endif

	// start window maximized
	glfwWindowHint(GLFW_MAXIMIZED, GLFW_TRUE);

	// Create a window
	mainWindow = glfwCreateWindow(width, height, "RAMY Procedural Generation Engine", NULL, NULL);

	if (!mainWindow) {
		printf("GLFW Window Creation failed!");
		glfwTerminate();
		return 1;
	}

	// Get buffer size info(whats on the window is the buffer)
	glfwGetFramebufferSize(mainWindow, &bufferWidth, &bufferHeight);

	// ------- Basically done with GLFW initialisation ------
	// ---------- Now it is time to initialise glew ---------


	// set GLEW context to my only window
	glfwMakeContextCurrent(mainWindow);

	// handle key and mouse input
	createCallbacks();

	// start with cursor enabled for editor interaction
	glfwSetInputMode(mainWindow, GLFW_CURSOR, GLFW_CURSOR_NORMAL);

	// allow experimental features
	glewExperimental = GL_TRUE;

	// initialise glew
	if (glewInit() != GLEW_OK)
	{
		printf("GLEW initialisation failed!");
		glfwDestroyWindow(mainWindow);
		glfwTerminate();
		return 1;
	}

	// set viewport size
	glEnable(GL_DEPTH_TEST);
	glEnable(GL_CULL_FACE);
	glCullFace(GL_BACK);
	glFrontFace(GL_CCW);

	glViewport(0, 0, bufferWidth, bufferHeight);

	// because of the static function, we have no way to know on which window the callback happens
	// this helps us get around that
	// this basically binds the glfw window to the pointer of my window object!
	glfwSetWindowUserPointer(mainWindow, this); // second parameter is any type of class

	return 0;
}

GLfloat Window::getXChange()
{
	GLfloat theChange = xChange;
	xChange = 0.0f;

	return theChange;
}

GLfloat Window::getYChange()
{
	GLfloat theChange = yChange;
	yChange = 0.0f;

	return theChange;
}
	
GLfloat Window::getYScrollChange()
{
	GLfloat theChange = yScrollChange;
	yScrollChange = 0.0f;
	return theChange;
}

void Window::setCursorEnabled(bool enabled)
{
	if (enabled == cursorEnabled) return;
	cursorEnabled = enabled;
	glfwSetInputMode(mainWindow, GLFW_CURSOR, enabled ? GLFW_CURSOR_NORMAL : GLFW_CURSOR_DISABLED);
	// The cursor jumps: not a movement
	mouseFirstMoved = true;
	xChange = yChange = 0.0f;
}

void Window::handleKeys(GLFWwindow* window, int key, int code, int action, int mode)
{
	// convert back the glfw pointer to normal window class pointer so that we can use the data
	Window* theWindow = static_cast<Window*>(glfwGetWindowUserPointer(window));

	if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS)
	{
		// Toggle cursor for ImGui interaction
		if (!theWindow->cursorEnabled || !theWindow->escapeBlocked) theWindow->setCursorEnabled(!theWindow->cursorEnabled);
	}

	if (key >= 0 && key < 1024)
	{
		if (action == GLFW_PRESS)
		{
			theWindow->keys[key] = true;
			// printf("Key pressed:%d\n", key);
		}
		else if (action == GLFW_RELEASE)
		{
			theWindow->keys[key] = false;
			// printf("Key released:%d\n", key);
		}
	}
}

void Window::handleMouse(GLFWwindow* window, double xPos, double yPos)
{
	Window* theWindow = static_cast<Window*>(glfwGetWindowUserPointer(window));

	// if its the very first movement
	if (theWindow->mouseFirstMoved)
	{
		theWindow->lastX = xPos;
		theWindow->lastY = yPos;
		theWindow->mouseFirstMoved = false;
	}

	theWindow->xChange += xPos - theWindow->lastX;
	// try to avoid inverted Y movement
	theWindow->yChange += theWindow->lastY - yPos;

	theWindow->lastX = xPos;
	theWindow->lastY = yPos;

	// this is how powerful the movement is
	//printf("x:%.6f, y:%.6f\n", theWindow->xChange, theWindow->yChange);
}

void Window::handleMouseButton(GLFWwindow* window, int button, int action, int mods)
{
	Window* theWindow = static_cast<Window*>(glfwGetWindowUserPointer(window));

	if (button >= 0 && button < 32)
	{
		if (action == GLFW_PRESS)
		{
			theWindow->mouseButtons[button] = true;
		}
		else if (action == GLFW_RELEASE)
		{
			theWindow->mouseButtons[button] = false;
		}
	}
}

void Window::handleScroll(GLFWwindow* window, double xOffset, double yOffset)
{
	Window* theWindow = static_cast<Window*>(glfwGetWindowUserPointer(window));
	theWindow->yScrollChange = (GLfloat)yOffset;
}

void Window::createCallbacks()
{
	glfwSetKeyCallback(mainWindow, handleKeys);
	glfwSetCursorPosCallback(mainWindow, handleMouse);
	glfwSetMouseButtonCallback(mainWindow, handleMouseButton);
	glfwSetScrollCallback(mainWindow, handleScroll);
}